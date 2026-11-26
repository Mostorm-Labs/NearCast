#pragma once
#include <windows.h>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include <stdexcept>
#include <string>
#include <utility>

// Windows cancels an injected contact if its owner stops updating it. Keep the
// simulated device clock independent of slow UI Automation and RPC assertions.
class NativeTouchInjector {
public:
    using Inject = std::function<BOOL(UINT32, const POINTER_TOUCH_INFO*)>;
private:
    Inject inject_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<POINTER_TOUCH_INFO> pending_;
    std::promise<void> completion_;
    bool requested_=false,stop_=false;
    std::exception_ptr failure_;
    std::thread thread_;

    void InjectFrame(std::vector<POINTER_TOUCH_INFO>& frame) {
        for (unsigned attempt=1;;++attempt) {
            LARGE_INTEGER now{};
            if (!QueryPerformanceCounter(&now)) throw std::runtime_error("native fixture performance clock failed");
            for (auto& point:frame) point.pointerInfo.PerformanceCount=now.QuadPart;
            if (inject_(UINT32(frame.size()),frame.data())) return;
            const DWORD error=GetLastError();
            if (error!=ERROR_NOT_READY || attempt==3)
                throw std::runtime_error("native fixture touch injection failed: "+std::to_string(error));
            // Windows can reject timestamps in the previous frame's 0.1 ms window.
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void Run(){
        std::map<UINT32,POINTER_TOUCH_INFO> held;
        for(;;){
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait_for(lock,std::chrono::milliseconds(20),[&]{return stop_||requested_;});
            if(stop_){
                std::vector<POINTER_TOUCH_INFO> release;
                for(const auto& entry:held){auto point=entry.second;point.pointerInfo.pointerFlags=POINTER_FLAG_UP|POINTER_FLAG_CANCELED;release.push_back(point);}
                if(!release.empty()) {
                    try { InjectFrame(release); }
                    catch (...) { /* The desktop may already be unavailable during teardown. */ }
                }
                return;
            }
            const bool command=requested_;
            auto frame=command?std::move(pending_):std::vector<POINTER_TOUCH_INFO>{};
            requested_=false;
            if(!command)for(const auto& entry:held){auto point=entry.second;point.pointerInfo.pointerFlags=POINTER_FLAG_UPDATE|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT;frame.push_back(point);}
            try{
                if(failure_)std::rethrow_exception(failure_);
                if(!frame.empty()){
                    InjectFrame(frame);
                    for(const auto& point:frame){const auto& info=point.pointerInfo;if(info.pointerFlags&POINTER_FLAG_UP)held.erase(info.pointerId);else held[info.pointerId]=point;}
                }
                if(command)completion_.set_value();
            }catch(...){failure_=std::current_exception();if(command)completion_.set_exception(failure_);}
        }
    }
public:
    explicit NativeTouchInjector(Inject inject=InjectTouchInput):inject_(std::move(inject)),thread_([this]{Run();}){}
    ~NativeTouchInjector(){ {std::lock_guard<std::mutex> lock(mutex_);stop_=true;}wake_.notify_one();thread_.join();}
    void Send(std::vector<POINTER_TOUCH_INFO> frame){
        std::future<void> done;
        {std::lock_guard<std::mutex> lock(mutex_);completion_=std::promise<void>{};done=completion_.get_future();pending_=std::move(frame);requested_=true;}
        wake_.notify_one();done.get();
    }
};
