#include "airplay/AirPlayProtocolService.h"
extern "C" {
#include "raop.h"
}
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <openssl/rand.h>

namespace nearcast::airplay {
struct AirPlayProtocolService::Impl {
    explicit Impl(ProtocolObserver& sink) : observer(sink) {}
    using PeerKey = std::array<unsigned char, 32>;
    using Clock = std::chrono::steady_clock;
    struct PasswordAttempt {
        PeerKey peer{};
        uint64_t id{}, challengeId{},codeGeneration{};
        std::array<char, 5> code{};
        Clock::time_point expires;
        unsigned failures{};
        bool pending = true;
    };
    struct Context {
        Impl& owner;
        uint64_t connectionId;
        uint64_t candidateId;
        mutable std::mutex mutex;
        float audioVolumeDb = 0.0f;
        bool active{};
        bool disconnecting{}; // Latched until this transport's scope is released.
        bool needsFreshAttempt{}; // HTTP owner only, after complete media teardown.
        uint64_t generation{};
        std::shared_ptr<PasswordAttempt> attempt;
        std::shared_ptr<PasswordAttempt> pairingPin;
        uint64_t requestChallengeId{}, announcedChallengeId{}, authorizedCandidateId{}, authorizedChallengeId{};
        PeerKey authorizedPeer{};
        std::array<char, 5> requestCode{}; // HTTP-thread copy; expiry cannot race native Digest reads.
        std::array<char,5> requestedPairingCode{};
        uint64_t requestedPairingGeneration{};
        bool accessRotatedForPresentation=false;
        ProtocolSnapshot snapshot;
        explicit Context(Impl& o) : owner(o), connectionId(o.nextConnectionId.fetch_add(1)), candidateId(o.nextCandidateId.fetch_add(1)) {}
        ~Context() { requestCode.fill(0);requestedPairingCode.fill(0); }
    };
    ProtocolObserver& observer;
    raop_t* core{};
    dnssd_t* discovery{};
    unsigned short listenPort{};
    std::atomic<uint64_t> nextId{1}; // Not reset on service restart: stale queued handles cannot alias.
    std::atomic<uint64_t> nextConnectionId{1}; // Control transport identity is independent of media/session IDs.
    std::atomic<uint64_t> nextCandidateId{1}, nextChallengeId{1};
    std::atomic<uint64_t> nextDisplayRequestId{1}; // UI occurrences never rotate authentication identity.
    bool randomPassword{}; // Immutable while the native service owns any callbacks.
    bool controlDiagnostics{};
    unsigned passwordTimeoutSeconds = 120, pendingPasswordLimit{};
    std::mutex passwordsMutex;
    ProtocolAccessCode accessCode;
    uint64_t nextCodeGeneration=1;
    static bool drawCode(std::array<char,5>& code)noexcept {
        unsigned short draw{};
        for(unsigned i=0;i<128;++i){
            if(RAND_bytes(reinterpret_cast<unsigned char*>(&draw),sizeof(draw))!=1)return false;
            if(draw<60000){std::snprintf(code.data(),code.size(),"%04u",static_cast<unsigned>(draw%10000));return true;}
        }
        return false;
    }
    bool prepareAccessCodeLocked()noexcept {
        std::array<char,5> fresh{};
        if(!drawCode(fresh)){accessCode={};return false;}
        accessCode={fresh,nextCodeGeneration++};return true;
    }
    std::map<PeerKey, std::shared_ptr<PasswordAttempt>> pendingPasswords;
    std::map<uint64_t, std::shared_ptr<PasswordAttempt>> pendingPairingPins;
    std::atomic<bool> registrationFailed{false};
    std::atomic<unsigned> registrationMask{0};
    std::atomic<bool> renamingOnOwner{false};
    mutable std::mutex contextsMutex;
    std::set<Context*> contexts;
    Config config;
    mutable std::mutex discoveryMutex;
    std::string currentName,pendingName,publishState="unpublished";
    bool renamePending=false;
    static void renameOnOwner(void* opaque) noexcept {
        auto& o=*static_cast<Impl*>(opaque);
        std::string name;{std::lock_guard<std::mutex> lock(o.discoveryMutex);name=o.pendingName;}
        dnssd_t* replacement=nullptr;auto* previous=o.discovery;bool success=false;
        o.renamingOnOwner.store(true);
        try {
            if(!o.config.advertise)success=true;
            else {
                unsigned mac[6]{};char bytes[6];int error=0;
                if(std::sscanf(o.config.receiverDeviceId.c_str(),"%2x:%2x:%2x:%2x:%2x:%2x",&mac[0],&mac[1],&mac[2],&mac[3],&mac[4],&mac[5])!=6)throw std::runtime_error("identity");
                for(unsigned i=0;i<6;++i)bytes[i]=static_cast<char>(mac[i]);
                replacement=dnssd_init(name.c_str(),static_cast<int>(name.size()),bytes,6,&error,o.randomPassword?3:0);
                if(!replacement||error)throw std::runtime_error("discovery initialization");
                if(previous){const auto features=dnssd_get_airplay_features(previous);for(unsigned i=0;i<64;++i)dnssd_set_airplay_features(replacement,i,(features>>i)&1);}
                o.registrationFailed.store(false);
                dnssd_set_registration_callback(replacement,registration,&o);
                // This task and every /info request run on the same HTTP owner.
                // Media RTP workers do not borrow discovery metadata.
                raop_set_dnssd(o.core,replacement);
                o.registrationMask.store(0);
                success=!dnssd_register_raop(replacement,o.listenPort)&&!dnssd_register_airplay(replacement,o.listenPort)&&!o.registrationFailed.load()&&o.registrationMask.load()==3;
                if(success){o.discovery=replacement;replacement=nullptr;dnssd_destroy(previous);}
                else {if(previous)raop_set_dnssd(o.core,previous);o.registrationFailed.store(false);}
            }
        }catch(...){if(previous)raop_set_dnssd(o.core,previous);}
        if(replacement)dnssd_destroy(replacement);
        o.registrationFailed.store(false); // A failed rename retains the old running service.
        o.renamingOnOwner.store(false);
        std::lock_guard<std::mutex> lock(o.discoveryMutex);
        if(success){o.currentName=name;o.config.name=name;}
        o.publishState=success?(o.config.advertise?"published":"unpublished"):"failed";
        o.renamePending=false;o.pendingName.clear();
    }
    static Context& context(void* cls) { return *static_cast<Context*>(cls); }
    static void ensureAttempt(Context& c) noexcept {
        if(!c.needsFreshAttempt)return;
        c.candidateId=c.owner.nextCandidateId.fetch_add(1);c.needsFreshAttempt=false;
        c.owner.observer.authenticationChanged({c.candidateId,0,0,ProtocolAuthenticationEvent::State::Incoming,"newCastingAttempt"});
    }
    static std::string claim(const char* text) {
        if (!text) return {};
        size_t n = 0; while (text[n] && n < 1024) ++n;
        return std::string(text, n);
    }
    static const char* password(void* cls, int* length) noexcept {
        *length = context(cls).owner.randomPassword ? -1 : 0; return nullptr;
    }
    void retirePasswordLocked(PasswordAttempt& a) noexcept {
        if (!a.pending) return;
        a.pending = false; a.code.fill(0);
        if (a.challengeId) observer.passwordDismissed(a.id, a.challengeId);
    }
    void expirePasswordsLocked(Clock::time_point now) noexcept {
        for (auto it = pendingPasswords.begin(); it != pendingPasswords.end();) {
            if (it->second->expires <= now) { observer.authenticationChanged({it->second->id,it->second->challengeId,0,ProtocolAuthenticationEvent::State::TimedOut,"timeout"});retirePasswordLocked(*it->second); it = pendingPasswords.erase(it); }
            else ++it;
        }
        for (auto it = pendingPairingPins.begin(); it != pendingPairingPins.end();) {
            if (it->second->expires <= now) { observer.authenticationChanged({it->second->id,it->second->challengeId,0,ProtocolAuthenticationEvent::State::TimedOut,"timeout"});retirePasswordLocked(*it->second); it = pendingPairingPins.erase(it); }
            else ++it;
        }
    }
    static void displayPairingPin(void* cls, char* pin) noexcept {
        auto& c=context(cls);auto& owner=c.owner;
        try {
            std::lock_guard<std::mutex> lock(owner.passwordsMutex);
            {std::lock_guard<std::mutex> contextLock(c.mutex);if(c.disconnecting)return;}
            ensureAttempt(c);
            owner.expirePasswordsLocked(Clock::now());
            if(c.pairingPin&&c.pairingPin->pending&&c.requestedPairingGeneration==c.pairingPin->codeGeneration){
                const auto& a=*c.pairingPin;const auto display=owner.nextDisplayRequestId.fetch_add(1);
                // A retransmission/new dialog occurrence is not a new secret,
                // proof generation or authentication deadline.
                owner.observer.passwordRequired({a.id,a.challengeId,a.code,ProtocolPasswordChallenge::Kind::PairingPin,display,a.codeGeneration});
                owner.observer.authenticationChanged({a.id,a.challengeId,display,ProtocolAuthenticationEvent::State::WaitingForPassword,"pairingPin"});
                return;
            }
            if(c.pairingPin){
                if(c.pairingPin->pending)owner.observer.authenticationChanged({c.pairingPin->id,c.pairingPin->challengeId,0,ProtocolAuthenticationEvent::State::Ended,"replacedChallenge"});
                owner.retirePasswordLocked(*c.pairingPin);owner.pendingPairingPins.erase(c.pairingPin->id);c.pairingPin.reset();
                c.needsFreshAttempt=true;ensureAttempt(c);
            }
            if(!pin || owner.pendingPairingPins.size()+owner.pendingPasswords.size()>=owner.pendingPasswordLimit)return;
            for(unsigned i=0;i<4;++i)if(pin[i]<'0'||pin[i]>'9')return;
            if(pin[4])return;
            auto a=std::make_shared<PasswordAttempt>();a->id=c.candidateId;a->challengeId=owner.nextChallengeId.fetch_add(1);
            std::copy_n(pin,4,a->code.begin());a->codeGeneration=c.requestedPairingGeneration;a->expires=Clock::now()+std::chrono::seconds(owner.passwordTimeoutSeconds);
            owner.pendingPairingPins.emplace(a->id,a);c.pairingPin=a;
            const auto display=owner.nextDisplayRequestId.fetch_add(1);
            owner.observer.passwordRequired({a->id,a->challengeId,a->code,ProtocolPasswordChallenge::Kind::PairingPin,display,a->codeGeneration});
            owner.observer.authenticationChanged({a->id,a->challengeId,display,ProtocolAuthenticationEvent::State::WaitingForPassword,"pairingPin"});
        }catch(...){}
    }
    static bool pairingPinValid(void* cls) noexcept {
        auto& c=context(cls);auto& owner=c.owner;std::lock_guard<std::mutex> lock(owner.passwordsMutex);
        owner.expirePasswordsLocked(Clock::now());return c.pairingPin&&c.pairingPin->pending;
    }
    static const char* pairingPin(void* cls)noexcept {
        auto& c=context(cls);auto& owner=c.owner;
        std::lock_guard<std::mutex> lock(owner.passwordsMutex);
        {std::lock_guard<std::mutex> contextLock(c.mutex);if(c.disconnecting)return nullptr;}
        owner.expirePasswordsLocked(Clock::now());
        if(c.pairingPin&&c.pairingPin->pending){
            c.requestedPairingCode=c.pairingPin->code;c.requestedPairingGeneration=c.pairingPin->codeGeneration;
            return c.requestedPairingCode.data();
        }
        if(!owner.accessCode.generation)return nullptr;
        c.requestedPairingCode=owner.accessCode.code;c.requestedPairingGeneration=owner.accessCode.generation;
        return c.requestedPairingCode.data();
    }
    static void pairingPinResult(void* cls,bool authenticated) noexcept {
        auto& c=context(cls);auto& owner=c.owner;std::lock_guard<std::mutex> lock(owner.passwordsMutex);
        if(c.pairingPin){owner.observer.authenticationChanged({c.pairingPin->id,c.pairingPin->challengeId,0,authenticated?ProtocolAuthenticationEvent::State::Authenticated:ProtocolAuthenticationEvent::State::Failed,authenticated?"authenticated":"wrongPin"});owner.retirePasswordLocked(*c.pairingPin);owner.pendingPairingPins.erase(c.pairingPin->id);c.pairingPin.reset();}
    }
    void announcePasswordLocked(Context& c,const PasswordAttempt& a) noexcept {
        c.announcedChallengeId=a.challengeId;
        const auto display=nextDisplayRequestId.fetch_add(1);
        observer.passwordRequired({a.id,a.challengeId,a.code,ProtocolPasswordChallenge::Kind::SessionPassword,display,a.codeGeneration});
        observer.authenticationChanged({a.id,a.challengeId,display,ProtocolAuthenticationEvent::State::WaitingForPassword,"passwordRequired"});
    }
    bool generatePasswordLocked(PasswordAttempt& a,Context& c,bool prepared=false) noexcept {
        std::array<char,5> code{};
        if(prepared){if(!accessCode.generation)return false;code=accessCode.code;}
        else if(!drawCode(code))return false;
        if (a.challengeId) observer.passwordDismissed(a.id, a.challengeId);
        a.code=code;a.codeGeneration=prepared?accessCode.generation:nextCodeGeneration++;
        a.challengeId = nextChallengeId.fetch_add(1); a.failures = 0;
        announcePasswordLocked(c,a); return true;
    }
    static const char* requestPassword(void* cls, const raop_session_info_t* info, uint64_t* challengeId) noexcept {
        *challengeId = 0;
        auto& c = context(cls); c.requestCode.fill(0); c.requestChallengeId = 0;
        if (!info || !info->peer_verified) return nullptr;
        try {
            auto& owner = c.owner; std::lock_guard<std::mutex> lock(owner.passwordsMutex);
            {std::lock_guard<std::mutex> contextLock(c.mutex);if(c.disconnecting)return nullptr;}
            ensureAttempt(c);
            const auto now = Clock::now(); owner.expirePasswordsLocked(now);
            PeerKey key{}; std::copy_n(info->peer_public_key, key.size(), key.begin());
            auto it = owner.pendingPasswords.find(key);
            if (it == owner.pendingPasswords.end()) {
                if (owner.pendingPasswords.size()+owner.pendingPairingPins.size() >= owner.pendingPasswordLimit) return nullptr;
                if(c.attempt){c.needsFreshAttempt=true;ensureAttempt(c);}
                auto a = std::make_shared<PasswordAttempt>(); a->peer = key;
                a->id = c.candidateId;
                a->expires = now + std::chrono::seconds(owner.passwordTimeoutSeconds);
                it = owner.pendingPasswords.emplace(key, a).first;
                if (!owner.generatePasswordLocked(*a,c,true)) { owner.pendingPasswords.erase(it); return nullptr; }
            }
            c.attempt = it->second; c.requestChallengeId = c.attempt->challengeId;
            if(c.candidateId!=c.attempt->id){
                owner.observer.authenticationChanged({c.candidateId,0,0,ProtocolAuthenticationEvent::State::Ended,"reconnectedAttempt"});
                c.candidateId=c.attempt->id;
            }
            // TCP loss may mean cancellation or a sender's authentication
            // reconnect. Preserve the verified-peer secret and fixed expiry,
            // but publish one new display occurrence on this transport. Mere
            // SETUP/Digest retries on the same transport must not pin the UI.
            if(c.announcedChallengeId!=c.attempt->challengeId)owner.announcePasswordLocked(c,*c.attempt);
            c.requestCode = c.attempt->code;
            *challengeId = c.requestChallengeId;
            return c.requestCode.data();
        } catch (...) { return nullptr; }
    }
    static bool passwordResult(void* cls, bool digestAuthenticated) noexcept {
        auto& c = context(cls); auto& owner = c.owner;
        std::lock_guard<std::mutex> lock(owner.passwordsMutex);
        owner.expirePasswordsLocked(Clock::now());
        auto a = c.attempt;
        if (!a || !a->pending || a->challengeId != c.requestChallengeId) return false;
        auto it = owner.pendingPasswords.find(a->peer);
        if (it == owner.pendingPasswords.end() || it->second != a) return false;
        c.requestCode.fill(0);
        if (!digestAuthenticated) {
            owner.observer.authenticationChanged({a->id,a->challengeId,0,ProtocolAuthenticationEvent::State::WaitingForPassword,"wrongPin"});
            if (++a->failures >= 5 && !owner.generatePasswordLocked(*a,c)) {
                owner.retirePasswordLocked(*a); owner.pendingPasswords.erase(it);
            }
            return false;
        }
        c.authorizedCandidateId = a->id; c.authorizedChallengeId = a->challengeId; c.authorizedPeer = a->peer;
        owner.observer.authenticationChanged({a->id,a->challengeId,0,ProtocolAuthenticationEvent::State::Authenticated,"authenticated"});
        owner.retirePasswordLocked(*a); owner.pendingPasswords.erase(it);
        return true;
    }
    void clearPasswords() noexcept {
        std::lock_guard<std::mutex> lock(passwordsMutex);
        for (auto& entry : pendingPasswords){observer.authenticationChanged({entry.second->id,entry.second->challengeId,0,ProtocolAuthenticationEvent::State::Ended,"receiverStop"});retirePasswordLocked(*entry.second);}
        pendingPasswords.clear();
        for (auto& entry : pendingPairingPins){observer.authenticationChanged({entry.second->id,entry.second->challengeId,0,ProtocolAuthenticationEvent::State::Ended,"receiverStop"});retirePasswordLocked(*entry.second);}
        pendingPairingPins.clear();
    }
    static int begin(void* cls, const raop_session_info_t* info) noexcept {
        auto& c = context(cls);
        try {
            { std::lock_guard<std::mutex> lock(c.mutex); if (c.disconnecting) return -1; }
            if (!info || !info->peer_verified) return -1;
            ensureAttempt(c);
            ProtocolSnapshot fresh;
            fresh.session.id = c.owner.nextId.fetch_add(1);
            fresh.session.generation = ++c.generation;
            std::copy_n(info->peer_public_key, 32, fresh.session.verifiedPeerKey.begin());
            fresh.session.claimedDeviceId = claim(info->device_id);
            fresh.session.claimedModel = claim(info->model);
            fresh.session.claimedName = claim(info->name);
            fresh.session.passwordAuthenticated = info->password_authenticated;
            if (c.owner.randomPassword && (!info->password_authenticated || !c.authorizedChallengeId ||
                c.authorizedPeer != fresh.session.verifiedPeerKey)) return -1;
            fresh.session.authenticationCandidateId = c.authorizedCandidateId;
            fresh.session.passwordChallengeId = c.authorizedChallengeId;
            if (!c.owner.observer.admit(fresh.session)) return -1;
            if(!c.authorizedCandidateId)c.owner.observer.authenticationChanged({c.candidateId,0,0,ProtocolAuthenticationEvent::State::Authenticated,"peerVerified"});
            // Stop-all can latch this transport while admission reserves the
            // external graph. Recheck and roll that reservation back precisely.
            {
                std::lock_guard<std::mutex> lock(c.mutex);
                if (!c.disconnecting) {
                    c.snapshot = std::move(fresh);
                    c.audioVolumeDb = 0.0f;
                    c.active = true;
                    c.accessRotatedForPresentation = false;
                    return 0;
                }
            }
            c.owner.observer.closed(fresh.session);return -1;
        } catch (...) { return -1; }
    }
    static void end(void* cls) noexcept {
        auto& c = context(cls);
        c.owner.observer.authenticationChanged({c.authorizedCandidateId?c.authorizedCandidateId:c.candidateId,c.authorizedChallengeId,0,ProtocolAuthenticationEvent::State::Ended,"sessionEnded"});
        c.authorizedCandidateId = c.authorizedChallengeId = c.requestChallengeId = c.announcedChallengeId = 0;
        c.authorizedPeer.fill(0); c.requestCode.fill(0); c.attempt.reset();
        c.needsFreshAttempt=true;
        // Native end follows all worker joins. No callback can still use this snapshot.
        { std::lock_guard<std::mutex> lock(c.mutex); c.active = false; }
        c.owner.observer.closed(c.snapshot.session);
    }
    struct DisconnectTarget { uint64_t id, generation; };
    static bool matchDisconnect(void* cls, void* opaque) noexcept {
        auto& c=context(cls);const auto& target=*static_cast<DisconnectTarget*>(opaque);
        std::lock_guard<std::mutex> lock(c.mutex);
        if(!c.active || c.snapshot.session.id!=target.id || c.snapshot.session.generation!=target.generation) return false;
        c.disconnecting=true;
        return true;
    }
    static void audio(void* cls, raop_ntp_t*, audio_decode_struct* data) noexcept {
        auto& c = context(cls); if (!data || data->data_len < 0) return;
        ProtocolMediaUnit unit;
        ProtocolAudioFormat format;
        {
            std::lock_guard<std::mutex> lock(c.mutex); if (!c.active) return;
            auto& s = c.snapshot; ++s.audioUnits; s.audioBytes += data->data_len;
            s.lastAudioLocalNs = data->ntp_time_local; s.lastAudioRemoteNs = data->ntp_time_remote;
            s.audioTimeValid = data->ntp_time_local != 0 && data->ntp_diagnostics.update_count != 0;
            unit = {data->data, static_cast<size_t>(data->data_len), data->ntp_time_local,
                    data->ntp_time_remote, s.audioTimeValid, data->rtp_time, data->seqnum};
            format = s.audio;
        }
        c.owner.observer.onAudio(c.snapshot.session, format, unit);
    }
    static void video(void* cls, raop_ntp_t* ntp, video_decode_struct* data) noexcept {
        auto& c = context(cls); if (!data || data->data_len < 0) return;
        raop_ntp_diagnostics_t timing{}; raop_ntp_get_diagnostics(ntp, &timing);
        ProtocolMediaUnit unit;
        ProtocolVideoFormat format;
        {
            std::lock_guard<std::mutex> lock(c.mutex); if (!c.active) return;
            auto& s = c.snapshot; ++s.videoUnits; s.videoBytes += data->data_len;
            s.lastVideoLocalNs = data->ntp_time_local; s.lastVideoRemoteNs = data->ntp_time_remote;
            s.videoTimeValid = data->ntp_time_local != 0 && timing.update_count != 0;
            unit = {data->data, static_cast<size_t>(data->data_len), data->ntp_time_local,
                    data->ntp_time_remote, s.videoTimeValid, 0, 0};
            format = s.video;
        }
        c.owner.observer.onVideo(c.snapshot.session, format, unit);
    }
    static void audioFormat(void* cls, unsigned char* ct, unsigned short* spf, bool* screen, bool* media, uint64_t* format) noexcept {
        auto& c = context(cls); ProtocolAudioFormat value{*ct, *spf, *format, 44100, *screen, *media};
        { std::lock_guard<std::mutex> lock(c.mutex); if (!c.active) return; c.snapshot.audio = value; }
        c.owner.observer.audioFormat(c.snapshot.session, value);
    }
    static int codec(void* cls, video_codec_t codec) noexcept {
        auto& c = context(cls);
        if (codec != VIDEO_CODEC_H264 && codec != VIDEO_CODEC_H265) return -1;
        ProtocolVideoFormat value;
        { std::lock_guard<std::mutex> lock(c.mutex); if (!c.active) return -1;
          c.snapshot.video.codec = codec == VIDEO_CODEC_H264 ? ProtocolVideoFormat::Codec::H264 : ProtocolVideoFormat::Codec::H265;
          value = c.snapshot.video; }
        c.owner.observer.videoFormat(c.snapshot.session, value); return 0;
    }
    static void size(void* cls, float* sw, float* sh, float* w, float* h) noexcept {
        auto& c = context(cls); ProtocolVideoFormat value;
        { std::lock_guard<std::mutex> lock(c.mutex); if (!c.active) return;
          auto& v = c.snapshot.video;
          v.sourceWidth = std::isfinite(*sw) ? *sw : 0; v.sourceHeight = std::isfinite(*sh) ? *sh : 0;
          v.displayWidth = std::isfinite(*w) ? *w : 0; v.displayHeight = std::isfinite(*h) ? *h : 0;
          v.sizeValid = std::isfinite(*sw) && std::isfinite(*sh) && std::isfinite(*w) && std::isfinite(*h) &&
                        *sw > 0 && *sh > 0 && *w > 0 && *h > 0; value = v; }
        c.owner.observer.videoFormat(c.snapshot.session, value);
    }
    static void discontinuity(void* cls, const char* kind, int reason) noexcept {
        auto& c = context(cls);
        { std::lock_guard<std::mutex> lock(c.mutex); if (!c.active) return;
          if (reason) ++c.snapshot.resets; else ++c.snapshot.flushes; }
        c.owner.observer.discontinuity(c.snapshot.session, kind, reason);
    }
    static void audioFlush(void* c) noexcept { discontinuity(c, "audio-flush", 0); }
    static void videoFlush(void* c) noexcept { discontinuity(c, "video-flush", 0); }
    static void reset(void* c, int reason) noexcept { discontinuity(c, "protocol-reset", reason); }
    static void videoReset(void* c) noexcept { discontinuity(c, "video-reset", 0); }
    static void pause(void* c) noexcept { discontinuity(c, "video-pause", 0); }
    static void resume(void* c) noexcept { discontinuity(c, "video-resume", 0); }
    static void feedback(void*) noexcept {}
    static void volume(void* cls, float decibels) noexcept {
        if (!std::isfinite(decibels)) return;
        auto& c = context(cls);
        {
            std::lock_guard<std::mutex> lock(c.mutex);
            if (!c.active || c.disconnecting || c.audioVolumeDb == decibels) return;
            c.audioVolumeDb = decibels;
        }
        c.owner.observer.audioVolumeChanged(c.snapshot.session, decibels);
    }
    static double reportedVolume(void* cls) noexcept {
        auto& c = context(cls);
        std::lock_guard<std::mutex> lock(c.mutex);
        return c.active ? c.audioVolumeDb : 0.0;
    }
    static void control(void* cls, const raop_control_diagnostic_t* input) noexcept {
        if (!input) return;
        // The versioned native seam contains enum values, never input strings.
        static_assert(RAOP_CONTROL_DIAGNOSTICS_API_VERSION == 1);
        static_assert(static_cast<int>(ProtocolControlDiagnostic::Stage::Closed) == RAOP_CONTROL_CLOSED);
        static_assert(static_cast<int>(ProtocolControlDiagnostic::Method::Other) == RAOP_METHOD_OTHER);
        static_assert(static_cast<int>(ProtocolControlDiagnostic::Path::Other) == RAOP_PATH_OTHER);
        static_assert(static_cast<int>(ProtocolControlDiagnostic::Protocol::Other) == RAOP_PROTOCOL_OTHER);
        auto& c = context(cls);
        ProtocolControlDiagnostic event;
        event.connectionId = c.connectionId; event.requestNumber = input->request_number;
        event.stage = static_cast<ProtocolControlDiagnostic::Stage>(input->stage);
        event.method = static_cast<ProtocolControlDiagnostic::Method>(input->method);
        event.path = static_cast<ProtocolControlDiagnostic::Path>(input->path);
        event.protocol = static_cast<ProtocolControlDiagnostic::Protocol>(input->protocol);
        event.status = input->status; event.cseqPresent = input->cseq_present;
        event.authorizationPresent = input->authorization_present; event.peerVerified = input->peer_verified;
        event.passwordAuthenticated = input->password_authenticated; event.mediaActive = input->media_active;
        c.owner.observer.controlDiagnostic(event);
    }
    static int create(void* cls, raop_callbacks_t* output) noexcept {
        auto& owner = *static_cast<Impl*>(cls);
        try {
            auto c = std::make_unique<Context>(owner);
            { std::lock_guard<std::mutex> lock(owner.contextsMutex); owner.contexts.insert(c.get()); }
            owner.observer.authenticationChanged({c->candidateId,0,0,ProtocolAuthenticationEvent::State::Incoming,"connectionOpened"});
            output->cls = c.release(); output->audio_process = audio; output->video_process = video;
            output->session_begin = begin; output->session_end = end; output->audio_get_format = audioFormat;
            output->video_set_codec = codec; output->video_report_size = size; output->conn_feedback = feedback;
            output->audio_flush = audioFlush; output->video_flush = videoFlush; output->conn_reset = reset;
            output->video_reset = videoReset; output->video_pause = pause; output->video_resume = resume;
            output->audio_set_volume = volume;
            output->audio_set_client_volume = reportedVolume;
            output->passwd = password;
            if (owner.controlDiagnostics) output->control_diagnostic = control;
            if (owner.randomPassword) {
                static_assert(RAOP_SESSION_PAIRING_PIN_API_VERSION==1);
                static_assert(RAOP_SESSION_PAIRING_PIN_PROVIDER_API_VERSION==1);
                output->pairing_pin=pairingPin;
                output->session_password = requestPassword; output->session_password_result = passwordResult;
                output->display_pin=displayPairingPin;output->pairing_pin_valid=pairingPinValid;output->pairing_pin_result=pairingPinResult;
            }
            return 0;
        } catch (...) { return -1; }
    }
    static void release(void* cls, const raop_callbacks_t* table) noexcept {
        auto& owner = *static_cast<Impl*>(cls); auto* c = static_cast<Context*>(table->cls);
        ProtocolAuthenticationEvent observation;
        {std::lock_guard<std::mutex> lock(owner.passwordsMutex);
            if(c->pairingPin){owner.retirePasswordLocked(*c->pairingPin);owner.pendingPairingPins.erase(c->pairingPin->id);c->pairingPin.reset();}
            observation={c->attempt?c->attempt->id:c->candidateId,c->attempt?c->attempt->challengeId:0,0,
                c->attempt&&c->attempt->pending?ProtocolAuthenticationEvent::State::WaitingForPassword:ProtocolAuthenticationEvent::State::Ended,"transportClosed"};
        }
        owner.observer.authenticationChanged(observation);
        // Releasing a TCP is not cancellation of the user's password dialog.
        // Pending attempts remain owned by the verified-peer registry until
        // authentication/timeout/stop, not by this callback scope.
        { std::lock_guard<std::mutex> lock(owner.contextsMutex); owner.contexts.erase(c); }
        delete c;
    }
    static void log(void* cls, int level, const char* text) noexcept {
        static_cast<Impl*>(cls)->observer.diagnostic(level, text);
    }
    static void registration(void* cls, const char* kind, int error, const char* name, unsigned short) noexcept {
        auto& owner = *static_cast<Impl*>(cls);
        if (error) owner.registrationFailed.store(true);
        else owner.registrationMask.fetch_or(std::string(kind)=="raop"?1U:2U);
        owner.observer.diagnostic(error ? 3 : 6, error ? "DNS-SD registration failed" : name);
    }
};
AirPlayProtocolService::AirPlayProtocolService(ProtocolObserver& o) : impl_(std::make_unique<Impl>(o)) {}
AirPlayProtocolService::~AirPlayProtocolService() { stop(); }
unsigned AirPlayProtocolService::transportBudget(unsigned n) noexcept {
    // Core resource capacity is independent of product UI preset choices.
    // Check the range before arithmetic, including for caller-supplied unsigned values.
    return n >= 1 && n <= 16 ? 3 * n + 4 : 0;
}
bool AirPlayProtocolService::start(const Config& config, std::string& error) {
    if (impl_->core) { error = "service is already started"; return false; }
    impl_->config=config;
    {std::lock_guard<std::mutex> lock(impl_->discoveryMutex);impl_->currentName=config.name;impl_->publishState=config.advertise?"pending":"unpublished";}
    const auto budget = transportBudget(config.capacityPreset);
    if (!budget || config.name.empty() || config.name.size() > 63 || !config.passwordAttemptTimeoutSeconds ||
        config.passwordAttemptTimeoutSeconds > 600) { error = "invalid capacity/name/password timeout"; return false; }
    if (config.advertise && config.keyFile.empty()) { error = "advertised service requires a private-key file path"; return false; }
    unsigned mac[6]{}; char trailing{};
    if (std::sscanf(config.receiverDeviceId.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x%c",
                    &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5], &trailing) != 6) {
        error = "receiver identity must be six hex octets"; return false;
    }
    raop_callbacks_t base{}; base.audio_process = Impl::audio; base.video_process = Impl::video;
    impl_->randomPassword = config.randomPassword;
    impl_->controlDiagnostics = config.controlDiagnostics;
    impl_->passwordTimeoutSeconds = config.passwordAttemptTimeoutSeconds; impl_->pendingPasswordLimit = budget;
    {std::lock_guard<std::mutex> lock(impl_->passwordsMutex);
        impl_->accessCode={};if(config.randomPassword&&!impl_->prepareAccessCodeLocked()){error="AirPlay access code preparation failed";return false;}}
    impl_->registrationFailed.store(false);
    impl_->registrationMask.store(0);
    impl_->core = raop_init(&base);
    if (!impl_->core) { error = "RAOP initialization failed"; return false; }
    raop_set_log_level(impl_->core, 3); raop_set_log_callback(impl_->core, Impl::log, impl_.get());
    raop_callback_factory_t factory{impl_.get(), Impl::create, Impl::release};
    if (raop_set_callback_factory(impl_->core, &factory) || raop_enable_session_service(impl_->core, budget) ||
        raop_init2(impl_->core, 0, config.receiverDeviceId.c_str(), config.keyFile.c_str())) {
        error = "RAOP session configuration failed"; stop(); return false;
    }
    impl_->listenPort = config.port;
    if (raop_start_httpd(impl_->core, &impl_->listenPort) <= 0) { error = "RAOP listener failed"; stop(); return false; }
    if (config.advertise) {
        char bytes[6]; for (int i = 0; i < 6; ++i) bytes[i] = static_cast<char>(mac[i]);
        int code{};
        // Random challenge (3), not a fixed password (2). Its pw=false TXT
        // allows SETUP to request the per-casting code. Unlike single-client
        // UxPlay -pw, this service must also advertise pairing below: verified
        // peer identity is mandatory for per-sender isolation and reconnects.
        impl_->discovery = dnssd_init(config.name.c_str(), static_cast<int>(config.name.size()), bytes, 6, &code, config.randomPassword ? 3 : 0);
        if (!impl_->discovery || code) { error = "DNS-SD initialization failed: " + std::to_string(code); stop(); return false; }
        dnssd_set_registration_callback(impl_->discovery, Impl::registration, impl_.get());
        // Mirror/audio + completed legacy pair-verify; no HLS, buffered audio or PTP claims.
        dnssd_set_airplay_features(impl_->discovery, 0, 0); dnssd_set_airplay_features(impl_->discovery, 4, 0);
        dnssd_set_airplay_features(impl_->discovery, 27, 1); dnssd_set_airplay_features(impl_->discovery, 42, 0);
        raop_set_dnssd(impl_->core, impl_->discovery);
        if (dnssd_register_raop(impl_->discovery, impl_->listenPort) || dnssd_register_airplay(impl_->discovery, impl_->listenPort)) {
            error = "DNS-SD registration request failed"; stop(); return false;
        }
    }
    {std::lock_guard<std::mutex> lock(impl_->discoveryMutex);impl_->publishState=!config.advertise?"unpublished":impl_->registrationFailed.load()?"failed":impl_->registrationMask.load()==3?"published":"pending";}
    error.clear(); return true;
}
void AirPlayProtocolService::stop() noexcept {
    // /info borrows DNS-SD metadata. Join HTTP before unregister frees that
    // metadata; keep the receiver public-key string alive until unregister.
    if (impl_->core) raop_stop_httpd(impl_->core);
    {std::lock_guard<std::mutex> lock(impl_->discoveryMutex);impl_->renamePending=false;impl_->pendingName.clear();impl_->publishState="unpublished";}
    impl_->clearPasswords();
    {std::lock_guard<std::mutex> lock(impl_->passwordsMutex);impl_->accessCode={};}
    if (impl_->discovery) { dnssd_unregister_airplay(impl_->discovery); dnssd_unregister_raop(impl_->discovery); }
    if (impl_->core) { raop_destroy(impl_->core); impl_->core = nullptr; }
    if (impl_->discovery) { dnssd_destroy(impl_->discovery); impl_->discovery = nullptr; }
    impl_->listenPort = 0;
}
unsigned short AirPlayProtocolService::port() const noexcept { return impl_->listenPort; }
bool AirPlayProtocolService::running() const noexcept {
    return impl_->core && (!impl_->registrationFailed.load()||impl_->renamingOnOwner.load()) && raop_is_running(impl_->core);
}
void AirPlayProtocolService::poll() noexcept {
    std::lock_guard<std::mutex> lock(impl_->passwordsMutex);
    impl_->expirePasswordsLocked(Impl::Clock::now());
}
bool AirPlayProtocolService::requestDisconnect(uint64_t id,uint64_t generation) noexcept {
    if(!id || !generation || !impl_->core) return false;
    static_assert(RAOP_SCOPED_DISCONNECT_API_VERSION==1);
    Impl::DisconnectTarget target{id,generation};
    return raop_request_session_disconnect(impl_->core,Impl::matchDisconnect,&target)==1;
}
unsigned AirPlayProtocolService::requestDisconnectAll() noexcept {
    if(!impl_->core)return 0;
    const auto match=+[](void* cls,void*)noexcept {
        auto& c=Impl::context(cls);std::lock_guard<std::mutex> lock(c.mutex);c.disconnecting=true;return true;
    };
    const auto count=raop_request_session_disconnect(impl_->core,match,nullptr);
    impl_->clearPasswords();return static_cast<unsigned>(count);
}
bool AirPlayProtocolService::requestRename(const std::string& name) noexcept {
    if(name.empty()||name.size()>63||!impl_->core)return false;
    std::lock_guard<std::mutex> lock(impl_->discoveryMutex);
    if(impl_->renamePending)return false;
    if(impl_->currentName==name)return true;
    impl_->pendingName=name;impl_->renamePending=true;
    if(!raop_request_owner_task(impl_->core,Impl::renameOnOwner,impl_.get())){impl_->pendingName.clear();impl_->renamePending=false;return false;}
    impl_->publishState="republishing";return true;
}
ProtocolDiscoveryState AirPlayProtocolService::discoveryState()const {
    std::lock_guard<std::mutex> lock(impl_->discoveryMutex);return {impl_->currentName,impl_->publishState};
}
ProtocolAccessCode AirPlayProtocolService::privateAccessCode()const {
    if(!running())return {};
    std::lock_guard<std::mutex> lock(impl_->passwordsMutex);return impl_->accessCode;
}
bool AirPlayProtocolService::presentationStarted(uint64_t id,uint64_t generation)noexcept {
    auto& s=*impl_;if(!s.randomPassword||!s.core)return false;bool fresh=false;
    {std::lock_guard<std::mutex> listLock(s.contextsMutex);for(auto* c:s.contexts){
        std::lock_guard<std::mutex> lock(c->mutex);
        if(c->active&&!c->disconnecting&&c->snapshot.session.id==id&&c->snapshot.session.generation==generation&&
            c->snapshot.session.passwordAuthenticated&&!c->accessRotatedForPresentation){c->accessRotatedForPresentation=true;fresh=true;break;}
    }}
    if(!fresh)return false;
    std::lock_guard<std::mutex> lock(s.passwordsMutex);
    if(s.prepareAccessCodeLocked())return true;
    s.observer.diagnostic(3,"AirPlay next access code unavailable after rotation failure");return false;
}
std::vector<ProtocolSnapshot> AirPlayProtocolService::snapshots() const {
    std::vector<ProtocolSnapshot> result;
    std::lock_guard<std::mutex> listLock(impl_->contextsMutex);
    for (auto* c : impl_->contexts) {
        std::lock_guard<std::mutex> lock(c->mutex); if (c->active) result.push_back(c->snapshot);
    }
    return result;
}
}
