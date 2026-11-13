#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace nearcast::webcast {
// NearCast product metadata, scoped to the authenticated media peer. It is
// self-declared classification, never identity proof or permission to inject.
inline nlohmann::json UnknownWebCastSource(){
    return {{"platform","unknown"},{"clientKind","unknown"},{"product","unknown"},{"displaySurface","unknown"}};
}
inline bool ValidWebCastSource(const nlohmann::json& source){
    if(!source.is_object()||source.size()!=4)return false;
    const auto oneOf=[&](const char* field,std::initializer_list<const char*> values){
        const auto it=source.find(field);if(it==source.end()||!it->is_string())return false;
        for(const auto value:values)if(*it==value)return true;return false;
    };
    if(!oneOf("platform",{"windows","macos","linux","android","ios","unknown"})||
       !oneOf("clientKind",{"desktop","mobile","web","unknown"})||
       !oneOf("displaySurface",{"monitor","window","browser","unknown"}))return false;
    const auto product=source.find("product");
    if(product==source.end()||!product->is_string())return false;
    const auto& value=product->get_ref<const std::string&>();
    if(value.empty()||value.size()>64)return false;
    for(const auto c:value)if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='.'))return false;
    return true;
}
inline bool NativeWebCastClient(const nlohmann::json& source){
    if(!ValidWebCastSource(source)||source.at("product")!="nearhub-cast")return false;
    return (source.at("clientKind")=="desktop"&&(source.at("platform")=="windows"||source.at("platform")=="macos"))||
        (source.at("clientKind")=="mobile"&&source.at("platform")=="android");
}
inline bool FullScreenWebCastInputSource(const nlohmann::json& source){
    return NativeWebCastClient(source)&&source.at("displaySurface")=="monitor";
}
}
