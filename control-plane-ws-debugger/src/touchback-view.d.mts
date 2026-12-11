export interface GestureSettings {rightClick:'two-finger-tap'|'long-press'|'both';rightHoldMs:number;scrollDirection:'follow-finger'|'reverse';feedback:boolean;}
export const defaultGestureSettings:Readonly<GestureSettings>;
export function parseGestureSettings(value:unknown):GestureSettings|null;
export function sourceSummary(source:unknown):string;
export interface TouchbackContext {
  surface?: 'receiver'|'controller'; capability?: unknown; synchronized?: boolean;
  busy?: boolean; masterEnabled?: boolean; canSetEnabled?: boolean; canSetResolution?: boolean; canSetInputMode?: boolean; inputModeKnown?: boolean; feedback?: string;
}
export interface TouchbackEntry {
  key: string; title: string; state?: Record<string,unknown>; target?: Record<string,unknown>; context?: TouchbackContext;
}
export interface TouchbackView {
  phase:string;label:string;tone:string;message:string;permission:string;request:string;input:string;supported:string;feedback:string;
  mode:{value:string;visible:boolean;enabled:boolean;description:string};
  gestures:{visible:boolean;enabled:boolean;value:GestureSettings;selectionHoldMs:number};
  action:{label:string;enabled:boolean;enable:boolean;unavailable?:boolean};quality:{visible:boolean;enabled:boolean;preference:string;label:string};
}
export function touchbackView(state:Record<string,unknown>|undefined,context?:TouchbackContext):TouchbackView;
export class TouchbackPanel {
  constructor(container:HTMLElement,handlers?:{onToggle?:(entry:TouchbackEntry,enabled:boolean)=>void;onResolution?:(entry:TouchbackEntry,value:string)=>void;onInputMode?:(entry:TouchbackEntry,value:string)=>void;onGestureSettings?:(entry:TouchbackEntry,value:GestureSettings)=>void});
  update(entries:TouchbackEntry[],context?:TouchbackContext):void;
}
