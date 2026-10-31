#include "webcast/WinHttpWebSocket.h"
#include <windows.h>
#include <winhttp.h>
#include <atomic>
#include <charconv>
#include <mutex>
#include <stdexcept>
#include <thread>
namespace nearcast::webcast {
namespace {
constexpr std::size_t MaxMessage=1024*1024;
std::string encode(const std::string& value) {
    std::string result; const char* hex="0123456789ABCDEF";
    for(unsigned char c:value) {
        if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~') result+=static_cast<char>(c);
        else {result+='%';result+=hex[c>>4];result+=hex[c&15];}
    }
    return result;
}
struct Handle {
    HINTERNET value=nullptr;
    explicit Handle(HINTERNET h=nullptr):value(h) {}
    ~Handle() {if(value)WinHttpCloseHandle(value);}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
};
}
WebSocketEndpoint ParseWebCastEndpoint(const std::string& url,bool allowLoopback) {
    bool secure=url.rfind("wss://",0)==0;
    auto prefix=secure?6U:5U;
    if(!secure&&url.rfind("ws://",0)!=0) throw std::invalid_argument("WebCast requires a WebSocket endpoint");
    auto authority=url.substr(prefix);
    if(!authority.empty()&&authority.back()=='/') authority.pop_back();
    if(authority.empty()||authority.find_first_of("/@?#\\ \r\n\t")!=std::string::npos||authority.find('\0')!=std::string::npos)
        throw std::invalid_argument("Invalid WebCast endpoint authority");
    std::string host,port;
    if(authority.front()=='[') {
        auto end=authority.find(']');
        if(end==std::string::npos) throw std::invalid_argument("Invalid IPv6 WebCast endpoint");
        host=authority.substr(1,end-1);
        if(host!="::1") throw std::invalid_argument("Only loopback IPv6 is supported by this endpoint profile");
        if(end+1<authority.size()) {if(authority[end+1]!=':') throw std::invalid_argument("Invalid endpoint port");port=authority.substr(end+2);}
    } else {
        auto colon=authority.find(':');host=authority.substr(0,colon);
        if(colon!=std::string::npos) port=authority.substr(colon+1);
        if(host.empty()) throw std::invalid_argument("Empty WebCast host");
        for(char& c:host) {
            if(c>='A'&&c<='Z') c=static_cast<char>(c-'A'+'a');
            if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='-')) throw std::invalid_argument("Invalid WebCast host");
        }
    }
    if(authority.back()==':') throw std::invalid_argument("Empty WebCast port");
    unsigned int number=secure?443:80;
    if(!port.empty()) {
        auto parsed=std::from_chars(port.data(),port.data()+port.size(),number);
        if(parsed.ec!=std::errc{}||parsed.ptr!=port.data()+port.size()||number==0||number>65535) throw std::invalid_argument("Invalid WebCast port");
    }
    if(!secure&&(!allowLoopback||(host!="127.0.0.1"&&host!="::1"))) throw std::invalid_argument("Insecure remote WebCast endpoint denied");
    return {std::wstring(host.begin(),host.end()),static_cast<std::uint16_t>(number),secure};
}
std::string WebCastReceiverPath(const std::string& name,const std::string& token) {
    if(name.empty()||name.size()>256||token.size()>4096) throw std::invalid_argument("Invalid WebCast query value");
    auto path="/?role=receiver&name="+encode(name);
    if(!token.empty()) path+="&token="+encode(token);
    return path;
}
struct WinHttpWebSocket::Impl {
    std::mutex mutex;
    std::thread worker;
    std::atomic<bool> stopping{false};
    HINTERNET socket=nullptr;
    bool used=false,closing=false;
    void CloseSocket() {
        std::lock_guard<std::mutex> lock(mutex);
        if(socket&&!closing) {closing=true;WinHttpWebSocketClose(socket,WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,nullptr,0);}
    }
    std::uint32_t Run(const WebSocketEndpoint& endpoint,const std::string& path,const Opened& opened,const Message& message) {
        Handle session(WinHttpOpen(L"NearHub Cast WebCast/1",endpoint.secure?WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY:WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0));
        if(!session.value) return GetLastError();
        if(!WinHttpSetTimeouts(session.value,2000,2000,2000,2000)) return GetLastError();
        Handle connection(WinHttpConnect(session.value,endpoint.host.c_str(),endpoint.port,0));
        if(!connection.value) return GetLastError();
        if(stopping) return ERROR_OPERATION_ABORTED;
        std::wstring target(path.begin(),path.end());
        Handle request(WinHttpOpenRequest(connection.value,L"GET",target.c_str(),nullptr,WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,endpoint.secure?WINHTTP_FLAG_SECURE:0));
        if(!request.value) return GetLastError();
        DWORD redirects=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if(!WinHttpSetOption(request.value,WINHTTP_OPTION_REDIRECT_POLICY,&redirects,sizeof redirects)
            ||!WinHttpSetOption(request.value,WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET,nullptr,0)) return GetLastError();
        // OS certificate and hostname validation remain enabled; no security flags override.
        if(!WinHttpSendRequest(request.value,WINHTTP_NO_ADDITIONAL_HEADERS,0,WINHTTP_NO_REQUEST_DATA,0,0,0)
            ||!WinHttpReceiveResponse(request.value,nullptr)) return GetLastError();
        DWORD status=0,size=sizeof status;
        if(!WinHttpQueryHeaders(request.value,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,WINHTTP_HEADER_NAME_BY_INDEX,&status,&size,WINHTTP_NO_HEADER_INDEX)) return GetLastError();
        if(status!=101) return ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
        Handle upgraded(WinHttpWebSocketCompleteUpgrade(request.value,0));
        if(!upgraded.value) return GetLastError();
        DWORD closeTimeout=500;
        if(!WinHttpSetOption(upgraded.value,WINHTTP_OPTION_WEB_SOCKET_CLOSE_TIMEOUT,&closeTimeout,sizeof closeTimeout)) return GetLastError();
        {
            std::lock_guard<std::mutex> lock(mutex);
            if(stopping) return ERROR_OPERATION_ABORTED;
            socket=upgraded.value;
        }
        std::uint32_t result=NO_ERROR;
        try {
            if(opened) opened();
            char bytes[16384]; std::string text;
            while(!stopping) {
                DWORD length=0; WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
                auto error=WinHttpWebSocketReceive(upgraded.value,bytes,sizeof bytes,&length,&type);
                if(error!=NO_ERROR) {result=stopping?NO_ERROR:error;break;}
                if(type==WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
                if((type!=WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE&&type!=WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE)
                    ||text.size()+length>MaxMessage) {result=ERROR_INVALID_DATA;break;}
                text.append(bytes,length);
                if(type==WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {if(message)message(text);text.clear();}
            }
        } catch(...) {result=ERROR_UNHANDLED_EXCEPTION;}
        {
            std::lock_guard<std::mutex> lock(mutex);
            if(!closing) WinHttpWebSocketClose(upgraded.value,WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,nullptr,0);
            socket=nullptr;closing=true;
        }
        return result;
    }
};
WinHttpWebSocket::WinHttpWebSocket():impl_(std::make_unique<Impl>()) {}
WinHttpWebSocket::~WinHttpWebSocket() {Stop();}
bool WinHttpWebSocket::Start(const std::string& url,const std::string& name,const std::string& token,Opened opened,Message message,Closed closed,bool allowLoopback) {
    if(impl_->used||impl_->stopping) return false;
    WebSocketEndpoint endpoint;std::string path;
    try {endpoint=ParseWebCastEndpoint(url,allowLoopback);path=WebCastReceiverPath(name,token);}catch(const std::invalid_argument&){return false;}
    impl_->used=true;
    impl_->worker=std::thread([state=impl_.get(),endpoint,path,opened=std::move(opened),message=std::move(message),closed=std::move(closed)] {
        auto result=state->Run(endpoint,path,opened,message);
        try {if(closed)closed(result);}catch(...) { /* no exception crosses the native owner thread */ }
    });
    return true;
}
bool WinHttpWebSocket::Send(const std::string& text) {
    if(text.size()>MaxMessage) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->socket&&!impl_->closing&&!impl_->stopping
        &&WinHttpWebSocketSend(impl_->socket,WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
            const_cast<char*>(text.data()),static_cast<DWORD>(text.size()))==NO_ERROR;
}
void WinHttpWebSocket::Stop() {
    impl_->stopping=true;impl_->CloseSocket();
    if(impl_->worker.joinable()&&impl_->worker.get_id()!=std::this_thread::get_id()) impl_->worker.join();
}
}
