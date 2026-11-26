import type { JsonObject } from "./unified-control";
const object=(v:unknown):JsonObject|undefined=>v!==null&&typeof v==="object"&&!Array.isArray(v)?v as JsonObject:undefined;
export type CodeProtocol = "airplay" | "webcast";
type WebCastCodeBackend = "cloud" | "local";
export class CastCodes {
  private pending = new Map<number, CodeProtocol>();
  private latest = new Map<CodeProtocol, number>();
  private values = new Map<CodeProtocol, JsonObject>();
  reset() { this.pending.clear(); this.latest.clear(); this.values.clear(); }
  track(id:number,params:JsonObject):CodeProtocol|undefined {
    const protocol=params.protocol??"airplay";
    if(protocol!=="airplay"&&protocol!=="webcast")return;
    if(this.latest.get(protocol)!==id){this.values.delete(protocol);this.pending.set(id,protocol);this.latest.set(protocol,id);}
    return protocol;
  }
  current(protocol:CodeProtocol):JsonObject|undefined {return this.latest.has(protocol)?undefined:this.values.get(protocol);}
  query(send: (method:string,params:JsonObject)=>number|undefined, protocol?:CodeProtocol) {
    for(const p of protocol?[protocol]:["airplay","webcast"] as CodeProtocol[]) {
      this.values.delete(p);const id=send("cast.getPinCodeConfig",{protocol:p,includeSecret:true,includeSensitive:true});
      if(id!==undefined)this.track(id,{protocol:p});
    }
  }
  accept(id:number,ok:boolean,result?:JsonObject) {
    const p=this.pending.get(id);if(!p)return;this.pending.delete(id);
    if(this.latest.get(p)!==id)return;this.latest.delete(p);this.values.delete(p);
    if(ok&&result&&(result.protocol===p||p==="airplay"&&result.protocol===undefined))this.values.set(p,result);
  }
  changed(name:string,data:JsonObject): CodeProtocol|undefined {
    if(name!=="cast.pinCodeRequired"&&name!=="cast.pinCodeChanged")return;
    const protocol=object(data.config)?.protocol??object(data.source)?.protocol;
    return protocol==="webcast"?"webcast":"airplay";
  }
  display(protocol:CodeProtocol, backend?:WebCastCodeBackend):string {
    if(this.latest.has(protocol))return "Reading current code…";
    const config=this.values.get(protocol);if(!config)return "Current code unavailable. Refresh to query.";
    const suffix=protocol==="webcast"&&!backend?` · ${String(config.backend??"unknown backend")}`:"";
    if(config.enabled===false)return `Disabled${suffix}`;
    const state=backend
      ? object(object(config.backends)?.[backend]) ?? (config.backend===backend ? config : undefined)
      : config;
    if(state?.hasPinCode!==true)return `No active code${suffix}`;
    const entries=Array.isArray(state.challenges)?state.challenges:[];
    const codes=entries.map(c=>{const v=object(c);return typeof v?.pinCode==="string"?`Attempt ${String(v.attemptId)}: ${v.pinCode}`:"";}).filter(Boolean);
    const prepared=state.scope==="access"&&typeof state.pinCode==="string"?`${state.pinCode} · next access code`:undefined;
    return (prepared??(codes.length?codes.join(" · "):typeof state.pinCode==="string"?state.pinCode:"Code withheld by receiver"))+suffix;
  }
}

// Store only a redacted diagnostic copy. Dedicated code display is memory-only.
// Nonsecret Raw frames retain their exact text, including numeric lexemes.
export function redactCredentials(value:unknown):unknown {
  if(Array.isArray(value))return value.map(redactCredentials);
  if(value&&typeof value==="object")return Object.fromEntries(Object.entries(value).map(([key,v])=>
    [key,/^(pinCode|pairCode|password|token|reconnectionToken)$/i.test(key)&&typeof v==="string"?"[redacted]":redactCredentials(v)]));
  return value;
}
