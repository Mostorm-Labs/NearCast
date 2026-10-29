#include "../tools/ProbeRunPolicy.h"
#include <iostream>
#include <stdexcept>
using nearcast::tools::ProbeRunLimitReached;
static void check(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
int main(){try{
    check(!ProbeRunLimitReached(599999,600,false),"bounded mode remains live before its deadline");
    check(ProbeRunLimitReached(600000,600,false),"bounded mode exits at its exact deadline");
    check(!ProbeRunLimitReached(86400000,600,true),"explicit until-closed mode must not time out after 24 hours");
    check(!ProbeRunLimitReached(UINT64_MAX,0,true),"zero reported deadline must not accidentally expire an unlimited run");
    check(ProbeRunLimitReached(UINT64_MAX,1800,false),"large elapsed values still expire bounded mode without overflow");
    std::cout<<"Explicit unbounded and unchanged finite run limits verified\n";
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
