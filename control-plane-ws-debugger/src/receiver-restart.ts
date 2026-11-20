import { invoke, isTauri } from "@tauri-apps/api/core";

type Target = { address: string; port: number };
type RestartPlan = {
  processId: number; startTicks: string; executable: string; port: number;
  binding: string; receiptHash: string; commandLine: string;
};
type Context = { endpoint: string; runtime: string; enabled: boolean; reconnect: (endpoint: string) => void };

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
  private reconnectingFrom?: string;
  private readonly desktop = isTauri();
  private readonly prepare: HTMLButtonElement;
  private readonly confirm: HTMLButtonElement;
  private readonly cancel: HTMLButtonElement;
  private readonly command: HTMLElement;
  private readonly status: HTMLElement;
  private readonly confirmation: HTMLElement;

  constructor(private readonly root: HTMLElement, private readonly changed: () => void) {
    this.prepare = root.querySelector<HTMLButtonElement>("[data-plan-restart]")!;
    this.confirm = root.querySelector<HTMLButtonElement>("[data-confirm-restart]")!;
    this.cancel = root.querySelector<HTMLButtonElement>("[data-cancel-restart]")!;
    this.command = root.querySelector<HTMLElement>("[data-restart-command]")!;
    this.status = root.querySelector<HTMLElement>("[data-restart-status]")!;
    this.confirmation = root.querySelector<HTMLElement>("[data-restart-confirmation]")!;
    this.prepare.addEventListener("click", () => void this.run(false));
    this.confirm.addEventListener("click", () => void this.run(true));
    this.cancel.addEventListener("click", () => {
      this.plan = undefined;
      this.commandLine = "";
      this.render();
    });
    this.render();
  }

  get busy(): boolean { return this.pending; }

  update(context: Context): void {
    if (this.context?.endpoint !== context.endpoint) {
      this.plan = undefined;
      this.commandLine = "";
      this.message = "";
      this.reconnectingFrom = undefined;
    } else if (this.context?.runtime !== context.runtime && this.plan) {
      this.plan = undefined;
      this.commandLine = "";
    }
    if (this.reconnectingFrom && context.enabled && context.runtime && this.reconnectingFrom !== context.runtime) {
      this.reconnectingFrom = undefined;
      this.message = "Receiver restarted and connected.";
    }
    this.context = context;
    this.render();
  }

  private render(): void {
    const endpoint = this.context?.endpoint ?? "";
    const local = !!localRestartTarget(endpoint);
    this.root.hidden = !this.desktop;
    this.prepare.disabled = !this.context?.enabled || !local || this.pending || !!this.plan;
    this.confirm.disabled = !this.context?.enabled || !local || this.pending || !this.plan;
    this.confirmation.hidden = !this.plan;
    this.command.textContent = this.commandLine;
    this.command.hidden = !this.commandLine;
    this.status.textContent = this.message || (endpoint && !local ? "Restart requires a local Windows receiver." : "");
    this.status.hidden = !this.status.textContent;
  }

  private async run(restart: boolean): Promise<void> {
    const context = this.context;
    const target = localRestartTarget(context?.endpoint ?? "");
    if (!this.desktop || !context?.enabled || !target || this.pending || (restart && !this.plan)) return;
    const expected = this.plan;
    this.plan = undefined;
    this.pending = true;
    this.message = restart ? "Restarting receiver…" : "Finding the local receiver…";
    this.changed();
    const sameEndpoint = () => this.context?.endpoint === context.endpoint;
    try {
      if (restart) {
        const result = await invoke<{ commandLine: string }>("restart_receiver", { ...target, expected });
        if (sameEndpoint()) {
          this.commandLine = result.commandLine;
          this.message = "Receiver restarted. Reconnecting…";
          this.reconnectingFrom = context.runtime;
          context.reconnect(context.endpoint);
        }
      } else {
        const plan = await invoke<RestartPlan>("receiver_restart_plan", target);
        if (sameEndpoint() && this.context?.runtime === context.runtime && context.runtime) {
          this.plan = plan;
          this.commandLine = plan.commandLine;
          this.message = "";
        }
      }
    } catch (error) {
      if (sameEndpoint()) this.message = String(error);
    } finally {
      this.pending = false;
      this.changed();
    }
  }
}
