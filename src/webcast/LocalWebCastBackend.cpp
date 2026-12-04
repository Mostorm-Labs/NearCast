#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <shlobj.h>
#include <sddl.h>
#include "webcast/LocalWebCastBackend.h"
#include "webcast/LocalWebCastSenderPage.h"
#include "webcast/LocalWebCastSignaling.h"
#include "webcast/LocalWebCastDiscovery.h"
#include "webcast/WebCastUnifiedHost.h"
#include <ixwebsocket/IXWebSocketServer.h>
#include <ixwebsocket/IXSocket.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <charconv>
#include <ctime>
#include <dns_sd.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>

namespace nearcast::webcast {
namespace {
std::uint64_t nowMs(){return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
std::string randomText(unsigned count){
    static const char alphabet[]="ABCDEFGHJKLMNPQRSTUVWXYZ23456789";std::string result(count,' ');
    if(RAND_bytes(reinterpret_cast<unsigned char*>(result.data()),static_cast<int>(count))!=1)throw std::runtime_error("local entropy unavailable");
    for(auto& c:result)c=alphabet[static_cast<unsigned char>(c)&31];return result;
}
std::string readPem(const std::filesystem::path& path){
    std::ifstream f(path,std::ios::binary);if(!f)throw std::runtime_error("local identity read");
    f.seekg(0,std::ios::end);const auto size=f.tellg();if(size<=0||size>65536)throw std::runtime_error("local identity size");
    std::string data(static_cast<std::size_t>(size),'\0');f.seekg(0);if(!f.read(data.data(),data.size()))throw std::runtime_error("local identity read");return data;
}
std::string publicKeyFingerprint(const std::filesystem::path& path){
    const auto pem=readPem(path);std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(pem.data(),static_cast<int>(pem.size())),BIO_free);
    std::unique_ptr<X509,decltype(&X509_free)> cert(PEM_read_bio_X509(bio.get(),nullptr,nullptr,nullptr),X509_free);
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(cert?X509_get_pubkey(cert.get()):nullptr,EVP_PKEY_free);
    if(!key)throw std::runtime_error("local public identity");
    unsigned char* der=nullptr;const auto size=i2d_PUBKEY(key.get(),&der);unsigned char digest[EVP_MAX_MD_SIZE]{};unsigned length=0;
    const bool okay=size>0&&EVP_Digest(der,size,digest,&length,EVP_sha256(),nullptr)==1&&length==32;OPENSSL_free(der);
    if(!okay)throw std::runtime_error("local public fingerprint");
    static constexpr char hex[]="0123456789ABCDEF";std::string result;result.reserve(64);
    for(unsigned i=0;i<length;++i){result+=hex[digest[i]>>4];result+=hex[digest[i]&15];}return result;
}
void writePem(const std::filesystem::path& path,BIO* bio){
    char* data=nullptr;const auto size=BIO_get_mem_data(bio,&data);std::ofstream f(path,std::ios::binary|std::ios::trunc);
    if(size<=0||!f||!f.write(data,size)||!f.flush())throw std::runtime_error("local identity save");
}
void protect(const std::filesystem::path& dir){
    std::filesystem::create_directories(dir);HANDLE token=nullptr;if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))throw std::runtime_error("local identity token");
    DWORD n=0;GetTokenInformation(token,TokenUser,nullptr,0,&n);std::vector<unsigned char> bytes(n);
    const bool ok=GetTokenInformation(token,TokenUser,bytes.data(),n,&n)!=FALSE;CloseHandle(token);if(!ok)throw std::runtime_error("local identity user");
    LPWSTR sid=nullptr;if(!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid,&sid))throw std::runtime_error("local identity SID");
    const auto acl=std::wstring(L"D:P(A;OICI;FA;;;")+sid+L")(A;OICI;FA;;;SY)";LocalFree(sid);PSECURITY_DESCRIPTOR d=nullptr;
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(),SDDL_REVISION_1,&d,nullptr))throw std::runtime_error("local identity descriptor");
    const bool secured=SetFileSecurityW(dir.c_str(),DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,d)!=FALSE;LocalFree(d);
    if(!secured)throw std::runtime_error("local identity ACL");
}
std::vector<std::string> localAddresses(const std::string& bind){
    if(bind!="0.0.0.0")return {bind};
    ULONG length=16384;std::vector<unsigned char> bytes(length);ULONG status=ERROR_BUFFER_OVERFLOW;
    for(unsigned attempt=0;attempt<3&&status==ERROR_BUFFER_OVERFLOW;++attempt){bytes.resize(length);status=GetAdaptersAddresses(AF_INET,GAA_FLAG_SKIP_ANYCAST|GAA_FLAG_SKIP_MULTICAST|GAA_FLAG_SKIP_DNS_SERVER,nullptr,reinterpret_cast<IP_ADAPTER_ADDRESSES*>(bytes.data()),&length);}
    std::vector<std::pair<ULONG,std::string>> ranked;
    if(status==NO_ERROR)for(auto* a=reinterpret_cast<IP_ADAPTER_ADDRESSES*>(bytes.data());a;a=a->Next)if(a->OperStatus==IfOperStatusUp&&a->IfType!=IF_TYPE_SOFTWARE_LOOPBACK)
        for(auto* u=a->FirstUnicastAddress;u;u=u->Next){char text[INET_ADDRSTRLEN]{};auto* address=reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
            if(address&&address->sin_family==AF_INET&&InetNtopA(AF_INET,&address->sin_addr,text,sizeof text))ranked.emplace_back(a->Ipv4Metric,text);}
    std::sort(ranked.begin(),ranked.end());std::vector<std::string> result;
    for(const auto& item:ranked)if(result.size()<4&&std::find(result.begin(),result.end(),item.second)==result.end())result.push_back(item.second);
    if(result.empty())result.push_back("127.0.0.1");return result;
}
void identity(const std::filesystem::path& dir,const std::vector<std::string>& addresses){
    protect(dir);HANDLE lock=CreateFileW((dir/L"identity.lock").c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(lock==INVALID_HANDLE_VALUE)throw std::runtime_error("local identity busy");
    struct Unlock {HANDLE h;~Unlock(){CloseHandle(h);}} unlock{lock};
    const auto certPath=dir/L"local-cert.pem",keyPath=dir/L"local-key.pem";
    EVP_PKEY* raw=nullptr;
    if(std::filesystem::exists(keyPath)){auto data=readPem(keyPath);auto* bio=BIO_new_mem_buf(data.data(),static_cast<int>(data.size()));raw=PEM_read_bio_PrivateKey(bio,nullptr,nullptr,nullptr);BIO_free(bio);if(!raw)throw std::runtime_error("local key invalid");}
    if(!raw){
        auto* ctx=EVP_PKEY_CTX_new_id(EVP_PKEY_EC,nullptr);const bool ok=ctx&&EVP_PKEY_keygen_init(ctx)>0&&EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx,NID_X9_62_prime256v1)>0&&EVP_PKEY_keygen(ctx,&raw)>0;EVP_PKEY_CTX_free(ctx);
        if(!ok)throw std::runtime_error("local TLS key generation");
        std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()),BIO_free);
        if(!bio||PEM_write_bio_PrivateKey(bio.get(),raw,nullptr,nullptr,0,nullptr,nullptr)!=1){EVP_PKEY_free(raw);throw std::runtime_error("local key save");}
        try{writePem(keyPath,bio.get());}catch(...){EVP_PKEY_free(raw);throw;}
    }
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(raw,EVP_PKEY_free);
    if(std::filesystem::exists(certPath)){
        const auto data=readPem(certPath);std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(data.data(),static_cast<int>(data.size())),BIO_free);
        std::unique_ptr<X509,decltype(&X509_free)> old(PEM_read_bio_X509(bio.get(),nullptr,nullptr,nullptr),X509_free);auto future=std::time(nullptr)+86400;
        bool valid=old&&X509_check_private_key(old.get(),key.get())==1&&X509_cmp_current_time(X509_get0_notBefore(old.get()))<0&&X509_cmp_time(X509_get0_notAfter(old.get()),&future)>0&&X509_check_host(old.get(),"localhost",9,0,nullptr)==1;
        if(valid)for(const auto& address:addresses)if(X509_check_ip_asc(old.get(),address.c_str(),0)!=1){valid=false;break;}
        if(valid)return;
    }
    // Reissue the public certificate for current LAN addresses, keeping this
    // installation's independently generated key stable. No AirPlay key access.
    std::unique_ptr<X509,decltype(&X509_free)> cert(X509_new(),X509_free);if(!cert)throw std::runtime_error("local certificate allocation");
    X509_set_version(cert.get(),2);unsigned char serial[16]{};if(RAND_bytes(serial,sizeof serial)!=1)throw std::runtime_error("local serial");serial[0]&=0x7f;
    auto* bn=BN_bin2bn(serial,sizeof serial,nullptr);auto* number=BN_to_ASN1_INTEGER(bn,nullptr);BN_free(bn);X509_set_serialNumber(cert.get(),number);ASN1_INTEGER_free(number);
    X509_gmtime_adj(X509_get_notBefore(cert.get()),-300);X509_gmtime_adj(X509_get_notAfter(cert.get()),365L*24*60*60);X509_set_pubkey(cert.get(),key.get());
    auto* name=X509_get_subject_name(cert.get());X509_NAME_add_entry_by_txt(name,"CN",MBSTRING_ASC,reinterpret_cast<const unsigned char*>("NearHub Cast Local WebCast"),-1,-1,0);X509_set_issuer_name(cert.get(),name);
    X509V3_CTX ctx{};X509V3_set_ctx(&ctx,cert.get(),cert.get(),nullptr,nullptr,0);
    auto extension=[&](int nid,const std::string& value){auto* e=X509V3_EXT_conf_nid(nullptr,&ctx,nid,const_cast<char*>(value.c_str()));if(!e)throw std::runtime_error("local certificate extension");const int ok=X509_add_ext(cert.get(),e,-1);X509_EXTENSION_free(e);if(ok!=1)throw std::runtime_error("local certificate extension");};
    std::string sans="DNS:localhost,IP:127.0.0.1";for(const auto& address:addresses)if(address!="127.0.0.1")sans+=",IP:"+address;
    extension(NID_subject_alt_name,sans);extension(NID_basic_constraints,"critical,CA:FALSE");extension(NID_key_usage,"critical,digitalSignature");extension(NID_ext_key_usage,"serverAuth");
    if(X509_sign(cert.get(),key.get(),EVP_sha256())<=0)throw std::runtime_error("local certificate sign");
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()),BIO_free);
    if(!bio||PEM_write_bio_X509(bio.get(),cert.get())!=1)throw std::runtime_error("local certificate save");writePem(certPath,bio.get());
}
std::map<std::string,std::string> query(const std::string& uri){
    std::map<std::string,std::string> out;auto at=uri.find('?');if(at==std::string::npos)return out;
    auto decode=[](const std::string& text){std::string result;for(std::size_t i=0;i<text.size();++i){if(text[i]=='%'){if(i+2>=text.size())throw std::runtime_error("query");auto hex=[](char c)->int{if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;if(c>='A'&&c<='F')return c-'A'+10;return -1;};const int a=hex(text[i+1]),b=hex(text[i+2]);if(a<0||b<0)throw std::runtime_error("query");result+=static_cast<char>(a*16+b);i+=2;}else result+=text[i]=='+'?' ':text[i];}return result;};
    std::istringstream parts(uri.substr(at+1));std::string part;while(std::getline(parts,part,'&')){auto split=part.find('=');if(split==std::string::npos||out.size()>=8)throw std::runtime_error("query");auto k=decode(part.substr(0,split)),v=decode(part.substr(split+1));if(!out.emplace(k,v).second||v.size()>4096)throw std::runtime_error("query");}return out;
}
class BoundedServer final:public ix::WebSocketServer {
    std::string deviceId_;
    std::function<bool()> showCode_;
    std::function<bool()> showTrust_;
    std::function<bool(const CodeDisplayRequest&)> showBackendCode_;
    std::string runtimeInstanceId_;
    CodeDisplayRateLimiter* limiter_;
    std::string jsonResponse(const std::string& status,const Json& body)const{
        const auto text=body.dump();return "HTTP/1.1 "+status+"\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Type: application/json\r\nContent-Length: "+std::to_string(text.size())+"\r\n\r\n"+text;
    }
    void handleConnection(std::unique_ptr<ix::Socket> socket,std::shared_ptr<ix::ConnectionState> state)override{
        const auto until=nowMs()+3000;auto cancel=[&]{return nowMs()>=until;};std::string head;char c=0;
        while(head.size()<16384&&head.find("\r\n\r\n")==std::string::npos){if(!socket->readByte(&c,cancel)){state->setTerminated();return;}head+=c;}
        std::istringstream input(head);std::string method,uri,version,line;input>>method>>uri>>version;std::getline(input,line);ix::WebSocketHttpHeaders headers;bool okay=head.size()<16384&&(method=="GET"||method=="POST")&&version=="HTTP/1.1"&&uri.size()<=4096;
        while(std::getline(input,line)&&line!="\r"){auto split=line.find(':');if(split==std::string::npos){okay=false;break;}auto value=line.substr(split+1);while(!value.empty()&&(value.front()==' '||value.front()=='\t'))value.erase(value.begin());if(!value.empty()&&value.back()=='\r')value.pop_back();
            auto key=line.substr(0,split);auto lower=key;std::transform(lower.begin(),lower.end(),lower.begin(),[](unsigned char c){return char(std::tolower(c));});
            // HTTP field names are case insensitive. Keep IX's canonical keys
            // and reject duplicate semantic fields regardless of spelling.
            for(const auto* known:{"Host","Origin","Upgrade","Connection","Content-Length","Transfer-Encoding","Content-Type","Sec-WebSocket-Key","Sec-WebSocket-Version","Sec-WebSocket-Protocol","Sec-WebSocket-Extensions"}){
                std::string candidate=known;std::transform(candidate.begin(),candidate.end(),candidate.begin(),[](unsigned char c){return char(std::tolower(c));});if(candidate==lower){key=known;break;}}
            if(!headers.emplace(key,value).second){okay=false;break;}}
        if((method!="POST"&&headers.count("Content-Length")&&headers["Content-Length"]!="0")||headers.count("Transfer-Encoding"))okay=false;
        if(okay&&headers["Upgrade"]=="websocket"){
            if(headers.count("Origin")&&headers["Origin"]!="https://"+headers["Host"])okay=false;
            if(okay){handleUpgrade(std::move(socket),state,std::make_shared<ix::HttpRequest>(uri,method,version,"",headers));state->setTerminated();return;}
        }
        const auto path=uri.substr(0,uri.find('?'));
        if(okay&&method=="POST"&&(path=="/nearcast/code-display"||path=="/nearcast/trust-display")){
            const bool trust=path=="/nearcast/trust-display";
            const auto resultFor=[trust](const std::string& id,const char* status){return trust?MakeTrustDisplayResult(id,status):MakeCodeDisplayResult(id,status);};
            const auto lengthIt=headers.find("Content-Length");std::size_t length=0;
            bool validLength=false;
            if(lengthIt!=headers.end()){
                const auto& value=lengthIt->second;const auto parsed=std::from_chars(value.data(),value.data()+value.size(),length);
                validLength=parsed.ec==std::errc{}&&parsed.ptr==value.data()+value.size();
            }
            if(!validLength||headers["Content-Type"]!="application/json"||
                (headers.count("Origin")&&headers["Origin"]!="https://"+headers["Host"])){
                socket->writeBytes(jsonResponse("400 Bad Request",resultFor("","invalid_argument")),cancel);state->setTerminated();return;
            }
            if(length>1024){socket->writeBytes(jsonResponse("413 Payload Too Large",resultFor("","invalid_argument")),cancel);state->setTerminated();return;}
            std::string body; if(length){const auto read=socket->readBytes(length,[](int,int){return true;},nullptr,cancel);if(!read.first){state->setTerminated();return;}body=read.second;}
            std::string error;const auto bodyJson=Json::parse(body,nullptr,false);
            const auto parsed=trust?ParseTrustDisplayRequest(bodyJson,deviceId_,error):ParseCodeDisplayRequest(bodyJson,deviceId_,error);Json result;
            const bool explicitBackend=parsed&&parsed->version==2;
            const auto& show=trust?showTrust_:showCode_;
            if(!parsed)result=resultFor("","invalid_argument");
            else if(explicitBackend?(!showBackendCode_):(!show))result=resultFor(parsed->requestId,"not_supported");
            else if(!limiter_||!limiter_->Allow(state->getRemoteIp(),nowMs()))result=resultFor(parsed->requestId,"rate_limited");
            else {bool shown=false;try{shown=explicitBackend?(parsed->runtimeInstanceId==runtimeInstanceId_&&showBackendCode_(*parsed)):show();}catch(...){}
                result=resultFor(parsed->requestId,shown?"shown":"unavailable");}
            if(explicitBackend){result["version"]=2;result["backend"]=parsed->backend;result["deviceId"]=deviceId_;result["runtimeInstanceId"]=runtimeInstanceId_;}
            socket->writeBytes(jsonResponse("200 OK",result),cancel);state->setTerminated();return;
        }
        const bool page=path=="/"||path=="/sender"||path=="/sender/"||path=="/index.html";const bool health=path=="/health";
        const auto body=okay?(page?std::string(LocalWebCastSenderPage()):health?std::string("{\"service\":\"nearcast-webcast\",\"version\":1}"):std::string("Not found")):std::string("Bad request");
        const auto status=!okay?"400 Bad Request":page||health?"200 OK":"404 Not Found";
        const auto response=std::string("HTTP/1.1 ")+status+"\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; media-src blob:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\nContent-Type: "+(page?"text/html; charset=utf-8":"application/json")+"\r\nContent-Length: "+std::to_string(body.size())+"\r\n\r\n"+body;
        socket->writeBytes(response,cancel);state->setTerminated();
    }
public:
    BoundedServer(unsigned port,const std::string& host,std::string deviceId,std::function<bool()> showCode,std::function<bool()> showTrust,CodeDisplayRateLimiter* limiter,std::string runtimeInstanceId,std::function<bool(const CodeDisplayRequest&)> backendCode):ix::WebSocketServer(port,host,16,40,3,AF_INET,10),deviceId_(std::move(deviceId)),showCode_(std::move(showCode)),showTrust_(std::move(showTrust)),showBackendCode_(std::move(backendCode)),runtimeInstanceId_(std::move(runtimeInstanceId)),limiter_(limiter){disablePerMessageDeflate();}
};
std::uint16_t ephemeralPort(){SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);if(s==INVALID_SOCKET)return 0;sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);int n=sizeof a;const bool ok=bind(s,reinterpret_cast<sockaddr*>(&a),sizeof a)==0&&getsockname(s,reinterpret_cast<sockaddr*>(&a),&n)==0;closesocket(s);return ok?ntohs(a.sin_port):0;}
class LocalTransport final:public WebCastTransport {
    ix::WebSocket socket_;std::string ca_,owner_;bool started_=false;
public:
    LocalTransport(std::string ca,std::string owner):ca_(std::move(ca)),owner_(std::move(owner)){}
    ~LocalTransport(){Stop();}
    bool Start(const std::string& endpoint,const std::string& name,const std::string& token,WinHttpWebSocket::Opened opened,WinHttpWebSocket::Message message,WinHttpWebSocket::Closed closed)override{
        if(started_)return false;started_=true;ix::SocketTLSOptions tls;tls.caFile=ca_;socket_.setTLSOptions(tls);socket_.disableAutomaticReconnection();
        socket_.setUrl(endpoint+WebCastReceiverPath(name,token)+"&owner="+owner_);
        // IX's default Origin uses wss:, whereas a browser's page origin uses
        // https:. Keep the same-origin server check strict for both clients.
        socket_.setExtraHeaders({{"Origin","https://"+endpoint.substr(6)}});
        socket_.setOnMessageCallback([opened=std::move(opened),message=std::move(message),closed=std::move(closed)](const ix::WebSocketMessagePtr& m){
            if(m->type==ix::WebSocketMessageType::Open){if(opened)opened();}
            else if(m->type==ix::WebSocketMessageType::Message){if(m->binary||m->str.size()>1024*1024){if(closed)closed(ERROR_INVALID_DATA);}else if(message)message(m->str);}
            else if(m->type==ix::WebSocketMessageType::Close||m->type==ix::WebSocketMessageType::Error){if(closed)closed(ERROR_CONNECTION_ABORTED);}
        });socket_.start();return true;
    }
    bool Send(const std::string& text)override{return text.size()<=1024*1024&&socket_.bufferedAmount()<4*1024*1024&&socket_.sendText(text).success;}
    void Stop()override{if(started_){socket_.stop();started_=false;}}
};
}
struct LocalWebCastBackend::Impl {
    struct State {
        std::mutex mutex;LocalWebCastSignaling model{randomText};std::map<std::string,std::weak_ptr<ix::WebSocket>> sockets;bool sealed=false;std::string owner,runtimeInstanceId;
        void deliver(const LocalSignalDeliveries& out){for(const auto& item:out){std::shared_ptr<ix::WebSocket> socket;
            {std::lock_guard<std::mutex> lock(mutex);if(sealed)return;auto i=sockets.find(item.connection);if(i!=sockets.end())socket=i->second.lock();}
            if(socket){if(item.close||socket->bufferedAmount()>4*1024*1024)socket->close(1008,"local signaling closed");else socket->sendText(item.message.dump());}
        }}
    };
    std::shared_ptr<State> state=std::make_shared<State>();std::unique_ptr<BoundedServer> server;
    LocalWebCastSnapshot snapshot;std::filesystem::path directory;std::vector<std::string> addresses;bool winsock=false;
    std::string deviceId="nearcast-local",displayName="NearCast";std::function<bool()> showCode;
    std::string fingerprint;
    DNSServiceRef mdns=nullptr;CodeDisplayRateLimiter codeDisplayLimiter{3,10000};
    bool codeDisplay=false,touchback=false,trustDisplay=false;
    bool localReady=false,cloudReady=false,backendSelection=false,discoveryDirty=false;
    std::string runtimeInstanceId;std::uint64_t statusRevision=1;
    std::uint64_t nextDiscoveryAttempt=0,nextAddressCheck=0;
    void Unpublish(){
        if(mdns){DNSServiceRefDeallocate(mdns);mdns=nullptr;}
        snapshot.discoveryRegistered=false;
    }
    static void DNSSD_API Registered(DNSServiceRef,DNSServiceFlags flags,DNSServiceErrorType error,
        const char*,const char*,const char*,void* context){
        auto& self=*static_cast<Impl*>(context);
        self.snapshot.discoveryRegistered=error==kDNSServiceErr_NoError&&(flags&kDNSServiceFlagsAdd)!=0;
        self.snapshot.discoveryError=error?error:self.snapshot.discoveryRegistered?kDNSServiceErr_NoError:kDNSServiceErr_Unknown;
    }
    void Publish(bool update=false){
        if(!update)Unpublish();snapshot.discoveryError=0;nextDiscoveryAttempt=nowMs()+5000;
        const auto host=addresses.empty()?std::string("localhost"):addresses.front();
        auto txt=BuildNearCastServiceTxt(deviceId,displayName,snapshot.port,codeDisplay,touchback,host,trustDisplay);
        if(txt.empty()){snapshot.discoveryError=kDNSServiceErr_BadParam;return;}
        if(backendSelection){txt["capability"]+=",signaling-select-v1,code-display-v2";txt["local-state"]=localReady?"ready":"unavailable";txt["cloud-state"]=cloudReady?"ready":"unavailable";txt["runtime"]=runtimeInstanceId;txt["status-rev"]=std::to_string(statusRevision);}
        TXTRecordRef record{};TXTRecordCreate(&record,0,nullptr);
        DNSServiceErrorType error=kDNSServiceErr_NoError;
        for(const auto& item:txt){
            // A DNS-SD character string includes both key and value in 255 bytes.
            if(item.first.size()+1+item.second.size()>255){error=kDNSServiceErr_BadParam;break;}
            error=TXTRecordSetValue(&record,item.first.c_str(),static_cast<uint8_t>(item.second.size()),item.second.data());
            if(error!=kDNSServiceErr_NoError)break;
        }
        if(error==kDNSServiceErr_NoError){
            if(update&&mdns)error=DNSServiceUpdateRecord(mdns,nullptr,0,TXTRecordGetLength(&record),TXTRecordGetBytesPtr(&record),0);
            else error=DNSServiceRegister(&mdns,0,0,displayName.c_str(),NearCastMdnsService,NearCastMdnsDomain,nullptr,
                htons(snapshot.port),TXTRecordGetLength(&record),TXTRecordGetBytesPtr(&record),Registered,this);
        }
        TXTRecordDeallocate(&record);snapshot.discoveryError=error;
        if(error!=kDNSServiceErr_NoError)Unpublish();
        else discoveryDirty=false;
    }
    void PollDiscovery(){
        const auto now=nowMs();
        if(discoveryDirty&&mdns)Publish(true);
        if(now>=nextAddressCheck){
            nextAddressCheck=now+5000;const auto current=localAddresses(bindAddress);
            if(current!=addresses){
                // Refresh certificate SANs before advertising a new address.
                try{identity(directory,current);addresses=current;Publish();}
                catch(...){Unpublish();snapshot.discoveryError=kDNSServiceErr_Unknown;nextDiscoveryAttempt=now+5000;}
            }
        }
        if(mdns){
            const auto fd=DNSServiceRefSockFD(mdns);fd_set ready;FD_ZERO(&ready);
            DNSServiceErrorType error=kDNSServiceErr_NoError;
            if(fd==INVALID_SOCKET)error=kDNSServiceErr_BadReference;
            else {FD_SET(fd,&ready);timeval timeout{};const int result=select(0,&ready,nullptr,nullptr,&timeout);
                if(result==SOCKET_ERROR)error=kDNSServiceErr_Unknown;
                else if(result>0)error=DNSServiceProcessResult(mdns);}
            if(error!=kDNSServiceErr_NoError)snapshot.discoveryError=error;
            if(snapshot.discoveryError){Unpublish();nextDiscoveryAttempt=now+5000;}
        }else if(now>=nextDiscoveryAttempt)Publish();
    }
    std::string bindAddress;
};
LocalWebCastBackend::LocalWebCastBackend():impl_(std::make_unique<Impl>()){}
LocalWebCastBackend::~LocalWebCastBackend(){Stop();}
bool LocalWebCastBackend::Start(const LocalWebCastOptions& options){
    auto& s=*impl_;if(s.server||s.state->sealed)return false;
    try{
        in_addr check{};if(InetPtonA(AF_INET,options.bindAddress.c_str(),&check)!=1){s.snapshot.error=1;return false;}
        WSADATA data{};if(WSAStartup(MAKEWORD(2,2),&data)!=0){s.snapshot.error=1;return false;}s.winsock=true;
        s.directory=options.dataDirectory;s.deviceId=options.deviceId;s.displayName=options.displayName;s.showCode=options.showCode;
        s.runtimeInstanceId=options.runtimeInstanceId;s.backendSelection=bool(options.showBackendCode)&&!s.runtimeInstanceId.empty()&&s.runtimeInstanceId.size()<=128;s.state->runtimeInstanceId=s.runtimeInstanceId;
        s.bindAddress=options.bindAddress;s.codeDisplay=options.advertiseCodeDisplay&&static_cast<bool>(options.showCode);s.touchback=options.advertiseTouchback;
        s.trustDisplay=static_cast<bool>(options.showTrust);
        if(s.deviceId.empty()||s.deviceId.size()>128||s.displayName.empty()||s.displayName.size()>128)return false;
        s.state->model.SetDisplayName(s.displayName);
        if(s.directory.empty()){PWSTR raw=nullptr;if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&raw)))throw std::runtime_error("local directory");s.directory=std::filesystem::path(raw)/L"NearCast"/L"webcast-local-tls";CoTaskMemFree(raw);}
        if(!s.directory.is_absolute())throw std::runtime_error("local directory must be absolute");
        s.addresses=localAddresses(options.bindAddress);identity(s.directory,s.addresses);s.fingerprint=publicKeyFingerprint(s.directory/L"local-cert.pem");s.state->owner=randomText(48);
        for(unsigned attempt=0;attempt<16;++attempt){unsigned port=options.port?static_cast<unsigned>(options.port)+attempt:ephemeralPort();if(!port||port>65535)continue;
            const auto showTrust=options.showTrust?std::function<bool()>([callback=options.showTrust,pin=s.fingerprint]{return callback(pin);}):std::function<bool()>{};
            auto server=std::make_unique<BoundedServer>(port,options.bindAddress,s.deviceId,s.codeDisplay?s.showCode:std::function<bool()>{},showTrust,&s.codeDisplayLimiter,s.runtimeInstanceId,s.codeDisplay&&s.backendSelection?options.showBackendCode:std::function<bool(const CodeDisplayRequest&)>{});ix::SocketTLSOptions tls;tls.tls=true;tls.certFile=(s.directory/L"local-cert.pem").u8string();tls.keyFile=(s.directory/L"local-key.pem").u8string();tls.caFile="NONE";server->setTLSOptions(tls);
            auto state=s.state;
            server->setOnConnectionCallback([state](std::weak_ptr<ix::WebSocket> weak,std::shared_ptr<ix::ConnectionState> connection){
                if(auto ws=weak.lock())ws->setOnMessageCallback([state,weak,connection](const ix::WebSocketMessagePtr& m){
                    LocalSignalDeliveries out;const auto id=connection->getId();
                    try{
                        {std::lock_guard<std::mutex> lock(state->mutex);if(state->sealed)return;
                            if(m->type==ix::WebSocketMessageType::Open){auto params=query(m->openInfo.uri);const auto role=params["role"];
                                const bool receiver=role=="receiver";
                                if((role!="sender"&&!receiver)||(receiver&&(connection->getRemoteIp()!="127.0.0.1"||params["owner"]!=state->owner))||
                                    (params.count("runtime")&&params["runtime"]!=state->runtimeInstanceId))out.push_back({id,{},true});
                                else {state->sockets[id]=weak;out=state->model.Open(id,receiver,params["token"],nowMs());}
                                if(!state->sockets.count(id))state->sockets[id]=weak;
                            } else if(m->type==ix::WebSocketMessageType::Message){if(m->binary)out.push_back({id,{},true});else out=state->model.Receive(id,m->str,nowMs());}
                            else if(m->type==ix::WebSocketMessageType::Close||m->type==ix::WebSocketMessageType::Error){out=state->model.Closed(id,nowMs());state->sockets.erase(id);}
                        }
                        state->deliver(out);
                    }catch(...){if(auto socket=weak.lock())socket->close(1008,"invalid local signaling");}
                });
            });
            if(server->listen().first){server->start();s.snapshot.running=true;s.snapshot.port=static_cast<std::uint16_t>(port);s.server=std::move(server);
                s.Publish();
                return true;}
        }
        s.snapshot.error=3;
    }catch(...){s.snapshot.error=2;}
    return false;
}
void LocalWebCastBackend::SetDisplayName(const std::string& name){
    auto& s=*impl_;if(!s.server||s.displayName==name)return;
    {
        std::lock_guard<std::mutex> lock(s.state->mutex);
        s.state->model.SetDisplayName(name);
    }
    s.displayName=name;
    ++s.statusRevision;
    s.Publish();
}
void LocalWebCastBackend::Poll(){auto& s=*impl_;if(!s.server)return;s.PollDiscovery();LocalSignalDeliveries out;{std::lock_guard<std::mutex> lock(s.state->mutex);if(s.state->sealed)return;out=s.state->model.Tick(nowMs());}s.state->deliver(out);}
void LocalWebCastBackend::UpdateAvailability(bool localReady,bool cloudReady){auto& s=*impl_;if(s.localReady==localReady&&s.cloudReady==cloudReady)return;s.localReady=localReady;s.cloudReady=cloudReady;++s.statusRevision;s.discoveryDirty=true;}
void LocalWebCastBackend::Stop(){auto& s=*impl_;{std::lock_guard<std::mutex> lock(s.state->mutex);s.state->sealed=true;s.state->model.Stop();s.state->sockets.clear();}s.Unpublish();if(s.server){s.server->stop();s.server.reset();}s.snapshot.running=false;if(s.winsock){WSACleanup();s.winsock=false;}}
LocalWebCastSnapshot LocalWebCastBackend::Snapshot()const{auto result=impl_->snapshot;std::lock_guard<std::mutex> lock(impl_->state->mutex);result.clients=impl_->state->model.Clients();return result;}
std::vector<std::string> LocalWebCastBackend::PrivateSenderUrls()const{std::vector<std::string> out;if(impl_->snapshot.running)for(const auto& address:impl_->addresses)out.push_back("https://"+address+":"+std::to_string(impl_->snapshot.port)+"/#/sender");return out;}
std::string LocalWebCastBackend::ReceiverEndpoint()const{return impl_->snapshot.running?"wss://localhost:"+std::to_string(impl_->snapshot.port):std::string{};}
std::string LocalWebCastBackend::DeviceId()const{return impl_->deviceId;}
std::string LocalWebCastBackend::PublicKeyFingerprint()const{return impl_->fingerprint;}
std::unique_ptr<WebCastTransport> LocalWebCastBackend::NewReceiverTransport()const{return std::make_unique<LocalTransport>((impl_->directory/L"local-cert.pem").u8string(),impl_->state->owner);}
}
