// Thin typed wrapper around the RaspiManager backend API.

export interface DeviceState {
  provisioned: boolean;
  username: string | null;
  hostname: string | null;
  network_mode: string | null;
  wifi_ssid: string | null;
  dev_mode: boolean;
  // True when a provisioned device lost its network and is only reachable via
  // the fallback AP: the SPA then forces the reconnect wizard.
  recovery_mode: boolean;
}

export interface LanStatus {
  ethernet_connected: boolean;
  internet: boolean;
  wifi_required: boolean;
}

export interface WifiNetwork {
  ssid: string;
  signal: number;
  security: string;
  in_use: boolean;
}

export interface ConnectionInfo {
  username: string;
  hostname: string;
  ip: string | null;
  mdns: string;
  ssh_command: string;
  vscode_host: string;
  vscode_uri: string;
}

export interface Stats {
  timestamp: number;
  cpu: {
    percent: number;
    per_core: number[];
    count: number;
    load_avg: number[];
    freq_mhz: number;
  };
  memory: {
    total: number;
    used: number;
    available: number;
    percent: number;
    swap_total: number;
    swap_used: number;
    swap_percent: number;
  };
  temperature_c: number | null;
  disk: { total: number; used: number; free: number; percent: number };
  uptime_seconds: number;
  processes: {
    total: number;
    top: { pid: number; name: string; user: string; cpu: number; mem: number }[];
  };
}

export interface HostInfo {
  hostname: string;
  model: string;
  os: string;
  kernel: string;
  addresses: Record<string, string[]>;
}

export interface Service {
  unit: string;
  description: string;
  load: string;
  active: string;
  sub: string;
  enabled: string;
}

export interface LogEntry {
  time: number | null;
  priority: string;
  unit: string;
  message: string;
}

export interface GpioPin {
  bcm: number;
  physical: number;
  name: string;
  function: string;
  mode: "input" | "output";
  value: number;
  pull: "off" | "up" | "down";
}

class ApiError extends Error {
  status: number;
  constructor(status: number, message: string) {
    super(message);
    this.status = status;
  }
}

async function req<T>(path: string, init?: RequestInit): Promise<T> {
  const res = await fetch(path, {
    headers: { "Content-Type": "application/json" },
    ...init,
  });
  if (!res.ok) {
    let detail = res.statusText;
    try {
      detail = (await res.json()).detail ?? detail;
    } catch {
      /* non-JSON error body */
    }
    throw new ApiError(res.status, detail);
  }
  return res.status === 204 ? (undefined as T) : ((await res.json()) as T);
}

export const api = {
  state: () => req<DeviceState>("/api/state"),

  // --- setup wizard ---
  lan: () => req<LanStatus>("/api/setup/lan"),
  scanWifi: () => req<{ networks: WifiNetwork[] }>("/api/setup/wifi/scan"),
  provision: (body: {
    username: string;
    password: string;
    network_mode: string;
    wifi_ssid?: string;
    wifi_password?: string;
  }) => req<{ ok: boolean; hostname: string; username: string }>(
    "/api/setup/provision",
    { method: "POST", body: JSON.stringify(body) }
  ),

  // --- network recovery (forced reconnect wizard) ---
  recoveryScanWifi: () =>
    req<{ networks: WifiNetwork[] }>("/api/recovery/wifi/scan"),
  recoveryConnect: (ssid: string, password?: string) =>
    req<{ ok: boolean; message: string }>("/api/recovery/wifi/connect", {
      method: "POST",
      body: JSON.stringify({ ssid, password }),
    }),

  // --- auth ---
  login: (username: string, password: string) =>
    req<{ ok: boolean; username: string }>("/api/auth/login", {
      method: "POST",
      body: JSON.stringify({ username, password }),
    }),
  logout: () => req<{ ok: boolean }>("/api/auth/logout", { method: "POST" }),
  me: () => req<{ username: string; hostname: string }>("/api/auth/me"),

  // --- dashboard ---
  info: () => req<HostInfo>("/api/system/info"),
  stats: () => req<Stats>("/api/system/stats"),
  connection: () => req<ConnectionInfo>("/api/system/connection"),

  // --- services ---
  services: () => req<{ services: Service[] }>("/api/system/services"),
  serviceAction: (unit: string, action: string) =>
    req<{ ok: boolean; message: string }>(
      `/api/system/services/${encodeURIComponent(unit)}`,
      { method: "POST", body: JSON.stringify({ action }) }
    ),

  // --- logs ---
  logs: (unit: string | null, lines = 200) =>
    req<{ entries: LogEntry[] }>(
      `/api/system/logs?lines=${lines}${unit ? `&unit=${encodeURIComponent(unit)}` : ""}`
    ),

  // --- gpio ---
  gpio: () => req<{ backend: string; pins: GpioPin[] }>("/api/system/gpio"),
  gpioConfigure: (bcm: number, mode: string, pull: string) =>
    req<{ ok: boolean; pins: GpioPin[] }>(`/api/system/gpio/${bcm}/configure`, {
      method: "POST",
      body: JSON.stringify({ mode, pull }),
    }),
  gpioWrite: (bcm: number, value: number) =>
    req<{ ok: boolean; pins: GpioPin[] }>(`/api/system/gpio/${bcm}/write`, {
      method: "POST",
      body: JSON.stringify({ value }),
    }),
};

export { ApiError };

// Build a same-origin WebSocket URL (works behind the Vite proxy and on-device).
export function wsUrl(path: string): string {
  const proto = location.protocol === "https:" ? "wss:" : "ws:";
  return `${proto}//${location.host}${path}`;
}
