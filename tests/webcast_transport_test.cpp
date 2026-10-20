#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include "webcast/WinHttpWebSocket.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace nearcast::webcast;
using namespace std::chrono_literals;
static void check(bool ok,const char* text) { if(!ok) throw std::runtime_error(text); }
static void sendAll(SOCKET s,const std::string& text) { std::size_t n=0; while(n<text.size()) { auto sent=send(s,text.data()+n,static_cast<int>(text.size()-n),0);check(sent>0,"fixture send");n+=sent; } }
static std::string readBytes(SOCKET s,std::size_t length) { std::string r(length,'\0');std::size_t n=0;while(n<length) {auto received=recv(s,&r[n],static_cast<int>(length-n),0);check(received>0,"fixture receive");n+=received;}return r; }
static std::string acceptKey(const std::string& key) {
    BCRYPT_ALG_HANDLE algorithm=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;
    check(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA1_ALGORITHM,nullptr,0)==0,"SHA1 provider");
    auto input=key+"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"; unsigned char bytes[20];
    check(BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0)==0,"SHA1 hash");
    auto status=BCryptHashData(hash,reinterpret_cast<PUCHAR>(input.data()),static_cast<ULONG>(input.size()),0);
    if(status==0) status=BCryptFinishHash(hash,bytes,sizeof bytes,0);
    BCryptDestroyHash(hash);BCryptCloseAlgorithmProvider(algorithm,0);check(status==0,"SHA1 finish");
    DWORD length=0;check(CryptBinaryToStringA(bytes,sizeof bytes,CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,nullptr,&length),"base64 size");
    std::string result(length,'\0');check(CryptBinaryToStringA(bytes,sizeof bytes,CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,result.data(),&length),"base64");result.resize(length);return result;
}
struct Server {
    SOCKET listener=INVALID_SOCKET,client=INVALID_SOCKET;
    std::uint16_t port=0;std::thread worker;std::exception_ptr failure;
    std::string request,clientMessage;std::function<void(Server&)> body;
    explicit Server(std::function<void(Server&)> fn):body(std::move(fn)) {
        listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);check(listener!=INVALID_SOCKET,"listener");
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        check(bind(listener,reinterpret_cast<sockaddr*>(&address),sizeof address)==0,"bind loopback");
        int length=sizeof address;check(getsockname(listener,reinterpret_cast<sockaddr*>(&address),&length)==0,"bound port");port=ntohs(address.sin_port);
        check(listen(listener,1)==0,"listen");
        worker=std::thread([this] {try {
            fd_set ready;FD_ZERO(&ready);FD_SET(listener,&ready);timeval timeout{5,0};
            check(select(0,&ready,nullptr,nullptr,&timeout)>0,"bounded fixture accept");
            client=accept(listener,nullptr,nullptr);check(client!=INVALID_SOCKET,"accept");DWORD receiveTimeout=4000;setsockopt(client,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&receiveTimeout),sizeof receiveTimeout);
            while(request.find("\r\n\r\n")==std::string::npos) {request+=readBytes(client,1);check(request.size()<16384,"bounded upgrade request");}
            auto start=request.find("Sec-WebSocket-Key: ");check(start!=std::string::npos,"WebSocket key");start+=19;
            auto key=request.substr(start,request.find("\r\n",start)-start);
            sendAll(client,"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: "+acceptKey(key)+"\r\n\r\n");
            body(*this);
        } catch(...) {failure=std::current_exception();} if(client!=INVALID_SOCKET)closesocket(client);});
    }
    ~Server() { if(worker.joinable())worker.join();if(listener!=INVALID_SOCKET)closesocket(listener); }
    void Join() {if(worker.joinable())worker.join();if(failure)std::rethrow_exception(failure);}
    std::string Url() const {return "ws://127.0.0.1:"+std::to_string(port)+"/";}
    void Frame(unsigned char opcode,const std::string& text,bool final=true) {
        std::string bytes;bytes+=static_cast<char>((final?0x80:0)|opcode);
        if(text.size()<126)bytes+=static_cast<char>(text.size());
        else {check(text.size()<=65535,"fixture frame bound");bytes+=static_cast<char>(126);bytes+=static_cast<char>(text.size()>>8);bytes+=static_cast<char>(text.size());}
        bytes+=text;sendAll(client,bytes);
    }
    std::string ReadFrame() {
        auto prefix=readBytes(client,2);std::size_t length=static_cast<unsigned char>(prefix[1])&127;
        if(length==126) {auto size=readBytes(client,2);length=(static_cast<unsigned char>(size[0])<<8)|static_cast<unsigned char>(size[1]);}
        check(length<=65535&&(static_cast<unsigned char>(prefix[1])&128),"masked bounded client frame");
        auto mask=readBytes(client,4),text=readBytes(client,length);for(std::size_t i=0;i<length;++i)text[i]^=mask[i%4];
        if((prefix[0]&15)==8) {Frame(8,text);return {};}
        return text;
    }
};
struct Events {
    std::mutex mutex;std::condition_variable cv;std::vector<std::string> messages;bool closed=false,opened=false;std::uint32_t error=0;
    bool Wait(std::function<bool()> predicate) {std::unique_lock<std::mutex> lock(mutex);return cv.wait_for(lock,5s,predicate);}
};
int main() {try {
    auto endpoint=ParseWebCastEndpoint("wss://cast.nearhub.us/");
    check(endpoint.secure&&endpoint.host==L"cast.nearhub.us"&&endpoint.port==443,"cloud endpoint uses verified TLS and default port 443");
    for(const auto& url:{"ws://cast.nearhub.us/","wss://user:secret@cast.nearhub.us/","wss://cast.nearhub.us/?role=sender","wss://cast.nearhub.us/#x","wss://cast.nearhub.us:0/","https://cast.nearhub.us/","ws://localhost/"}) {
        bool denied=false;try {ParseWebCastEndpoint(url,true);}catch(const std::invalid_argument&){denied=true;}check(denied,"unsafe endpoint rejected");
    }
    check(WebCastReceiverPath("name &=","private&token")=="/?role=receiver&name=name%20%26%3D&token=private%26token","query values cannot inject role or token");
    WSADATA data;check(WSAStartup(MAKEWORD(2,2),&data)==0,"winsock startup");
    {
        Server server([](Server& s) {s.Frame(1,"{\"type\":",false);s.Frame(0,"\"ping\",\"ts\":7}");s.clientMessage=s.ReadFrame();s.ReadFrame();});
        Events events;WinHttpWebSocket socket;
        check(socket.Start(server.Url(),"Native",{},[&] {std::lock_guard<std::mutex> lock(events.mutex);events.opened=true;events.cv.notify_all();},[&](const std::string& text) {
            socket.Send("{\"type\":\"pong\",\"ts\":7}");std::lock_guard<std::mutex> lock(events.mutex);events.messages.push_back(text);events.cv.notify_all();
        },[&](std::uint32_t error) {std::lock_guard<std::mutex> lock(events.mutex);events.closed=true;events.error=error;events.cv.notify_all();},true),"native loopback transport starts");
        check(events.Wait([&] {return !events.messages.empty()||events.closed;}),"native exchange bounded");
        {std::lock_guard<std::mutex> lock(events.mutex);check(events.messages.size()==1&&events.messages[0]=="{\"type\":\"ping\",\"ts\":7}","fragments delivered only as complete text message");}
        auto begin=std::chrono::steady_clock::now();socket.Stop();check(std::chrono::steady_clock::now()-begin<2s,"stop interrupts a blocked receive and joins worker");socket.Stop();server.Join();
        check(server.request.find("GET /?role=receiver&name=Native HTTP/1.1")!=std::string::npos&&server.clientMessage=="{\"type\":\"pong\",\"ts\":7}","actual wire request and reply match receiver protocol");
        check(!socket.Start(server.Url(),"Native",{},[]{},[](const std::string&){},[](std::uint32_t){},true),"stopped owner cannot restart accidentally");
    }
    for(bool binary:{false,true}) {
        Server server([binary](Server& s) {
            if(binary)s.Frame(2,"binary");else for(int i=0;i<257;++i)s.Frame(i==0?1:0,std::string(4096,'x'),false);
            char bytes[128];recv(s.client,bytes,sizeof bytes,0);
        });
        Events events;WinHttpWebSocket socket;
        check(socket.Start(server.Url(),"bounded",{},[]{},[&](const std::string&){std::lock_guard<std::mutex> lock(events.mutex);events.messages.push_back("unexpected");},[&](std::uint32_t error){std::lock_guard<std::mutex> lock(events.mutex);events.closed=true;events.error=error;events.cv.notify_all();},true),"hostile frame connection starts");
        check(events.Wait([&]{return events.closed;}),"invalid frames terminate bounded connection");socket.Stop();server.Join();
        check(events.error!=0&&events.messages.empty(),"binary or oversized text is never forwarded as signaling JSON");
    }
    WSACleanup();std::cout<<"WebCast WinHTTP endpoint, real wire, fragmentation and cancellation tests passed\n";
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
