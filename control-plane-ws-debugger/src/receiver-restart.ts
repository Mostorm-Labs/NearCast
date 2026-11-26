import { invoke, isTauri } from "@tauri-apps/api/core";
import type { JsonValue } from "./unified-control";

type Target = { address: string; port: number };
type RestartPlan = {
  processId: number; startTicks: string; executable: string; port: number;
  binding: string; nextPort: number; nextBinding: string;
  receiptHash: string; commandLine: string; localOnly?: boolean;
};
type RestartResult = { commandLine: string; address: string; port: number };
type Context = {
  endpoint: string;
  runtime: string;
  storeRevision: JsonValue | undefined;
  enabled: boolean;
  connectionError?: string;
  canEditLocally: boolean;
  reconnect: (current: string, next: string) => void;
};

export function localRestartTarget(endpoint: string): Target | undefined {
  try {
    const url = new URL(endpoint);
    if (url.protocol !== "ws:" || url.username || url.password || url.pathname !== "/" || url.search || url.hash) return;
    const address = url.hostname === "[::1]" ? "::1" : url.hostname;
    if (["127.0.0.1", "::1", "localhost"].includes(address)) {
      const port = Number(url.port || "80");
      if (port > 0) return { address, port };
    }
  } catch { /* Invalid endpoints have no local restart target. */ }
}

export class ReceiverRestartControls {
  private context?: Context;
  private plan?: RestartPlan;
  private commandLine = "";
  private message = "";
  private pending = false;
  private reconnecting?: { runtime: string; endpoint: string };
  private readonly desktop = isTauri();
  private readonly prepare: HTMLButtonElement;
  private readonly prepareLocal: HTMLButtonElement;
  private readonly confirm: HTMLButtonElement;
  private readonly cancel: HTMLButtonElement;
  private readonly command: HTMLElement;
  private readonly status: HTMLElement;
  private readonly dialog: HTMLDialogElement;
  private readonly notice: HTMLElement;

  constructor(private readonly root: HTMLElement, private readonly changed: () => void) {
    this.prepare = root.querySelector<HTMLButtonElement>("[data-plan-restart]")!;
    this.prepareLocal = root.querySelector<HTMLButtonElement>("[data-plan-local-restart]")!;
    this.confirm = root.querySelector<HTMLButtonElement>("[data-confirm-restart]")!;
    this.cancel = root.querySelector<HTMLButtonElement>("[data-cancel-restart]")!;
    this.command = root.querySelector<HTMLElement>("[data-restart-command]")!;
    this.status = root.querySelector<HTMLElement>("[data-restart-status]")!;
    this.dialog = root.querySelector<HTMLDialogElement>("dialog")!;
    this.notice = root.querySelector<HTMLElement>("[data-restart-notice]")!;
    this.prepare.addEventListener("click", () => void this.run(false));
    this.prepareLocal.addEventListener("click", () => void this.run(false, true));
    this.confirm.addEventListener("click", () => void this.run(true));
    this.cancel.addEventListener("click", () => this.dismiss());
    this.dialog.addEventListener("cancel", event => {
      event.preventDefault();
      this.dismiss();
    });
    this.render();
  }

  get busy(): boolean { return this.pending; }

  private dismiss(): void {
    if (this.pending) return;
    this.plan = undefined;
    this.commandLine = "";
    this.message = "";
    this.dialog.close();
    this.render();
  }

  update(context: Context): void {
    if (this.context?.endpoint !== context.endpoint) {
      this.plan = undefined;
      if (this.reconnecting?.endpoint !== context.endpoint) {
        this.commandLine = "";
        this.message = "";
        this.reconnecting = undefined;
      }
    } else if (this.plan && (this.context?.runtime !== context.runtime || this.context?.storeRevision !== context.storeRevision)) {
      this.plan = undefined;
      this.commandLine = "";
      this.message = "Receiver settings changed. Review a new restart plan.";
    }
    if (this.reconnecting?.endpoint === context.endpoint) {
      if (context.enabled && context.runtime && this.reconnecting.runtime !== context.runtime) {
        this.reconnecting = undefined;
        this.message = `Receiver restarted and connected at ${context.endpoint}`;
      } else if (context.connectionError) {
        this.reconnecting = undefined;
        this.message = `Receiver restarted. ${context.connectionError}`;
      }
    }
    this.context = context;
    this.render();
  }

  private render(): void {
    const endpoint = this.context?.endpoint ?? "";
    const local = !!localRestartTarget(endpoint);
    this.root.hidden = !this.desktop;
    this.root.title = endpoint && !local ? "Restart requires a local Windows receiver." :
      !this.context?.enabled && !this.pending ? "Connect to the local receiver to restart it." : "";
    this.prepare.disabled = !this.context?.enabled || !local || this.pending || !!this.plan;
    this.prepareLocal.hidden = !local || !this.context?.canEditLocally;
    this.prepareLocal.disabled = this.prepare.disabled;
    this.confirm.disabled = !this.context?.enabled || !local || this.pending || !this.plan;
    this.confirm.hidden = !this.plan;
    this.cancel.disabled = this.pending;
    this.cancel.textContent = this.plan ? "Cancel" : "Close";
    this.notice.hidden = !this.plan;
    if (this.plan) {
      const binding = this.plan.nextBinding.includes(":") ? `[${this.plan.nextBinding}]` : this.plan.nextBinding;
      this.notice.textContent = `Active casts will end. Next WS listener ${binding}:${this.plan.nextPort}.` +
        (this.plan.localOnly ? " This run will only accept local connections." : "");
    }
    this.command.textContent = this.commandLine;
    this.command.hidden = !this.commandLine;
    this.status.textContent = this.message;
    this.status.hidden = !this.message;
  }

  private async run(restart: boolean, localOnly = false): Promise<void> {
    const context = this.context;
    const target = localRestartTarget(context?.endpoint ?? "");
    if (!this.desktop || !context?.enabled || !target || this.pending || (restart && !this.plan) ||
        (localOnly && !context.canEditLocally)) return;
    const expected = this.plan;
    this.plan = undefined;
    this.pending = true;
    this.message = restart ? "Restarting receiver…" : "Finding the local receiver…";
    const sameEndpoint = () => this.context?.endpoint === context.endpoint;
    try {
      if (!this.dialog.open) this.dialog.showModal();
      this.changed();
      if (restart) {
        const result = await invoke<RestartResult>("restart_receiver", { ...target, expected });
        if (sameEndpoint()) {
          const address = result.address === "::1" ? "[::1]" : result.address;
          const next = new URL(`ws://${address}:${result.port}/`).href;
          this.commandLine = result.commandLine;
          this.message = "Receiver restarted. Reconnecting…";
          this.reconnecting = { runtime: context.runtime, endpoint: next };
          context.reconnect(context.endpoint, next);
        }
      } else {
        const plan = await invoke<RestartPlan>("receiver_restart_plan", localOnly ? { ...target, localOnly } : target);
        if (sameEndpoint() && this.context?.runtime === context.runtime && context.runtime &&
            this.context.storeRevision === context.storeRevision) {
          this.plan = plan;
          this.commandLine = plan.commandLine;
          this.message = "";
        } else if (sameEndpoint()) {
          this.message = "Receiver settings changed. Review a new restart plan.";
        }
      }
    } catch (error) {
      if (sameEndpoint()) this.message = String(error);
    } finally {
      this.pending = false;
      this.changed();
      if (this.dialog.open) this.cancel.focus();
    }
  }
}
