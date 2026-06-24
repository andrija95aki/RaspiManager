import { useEffect, useState } from "react";
import { api, type HostInfo } from "../../api";
import { SystemMonitor } from "./SystemMonitor";
import { Terminal } from "./Terminal";
import { Connection } from "./Connection";
import { Services } from "./Services";
import { Logs } from "./Logs";
import { Gpio } from "./Gpio";

interface Props {
  onLogout: () => void;
}

type Tab = "monitor" | "terminal" | "services" | "logs" | "gpio" | "connection";

const TABS: { id: Tab; label: string; ico: string }[] = [
  { id: "monitor", label: "System Monitor", ico: "📊" },
  { id: "terminal", label: "Terminal", ico: "▸_" },
  { id: "services", label: "Services", ico: "⚙️" },
  { id: "logs", label: "Logs", ico: "📜" },
  { id: "gpio", label: "GPIO", ico: "📌" },
  { id: "connection", label: "SSH & VS Code", ico: "🔌" },
];

export function Dashboard({ onLogout }: Props) {
  const [tab, setTab] = useState<Tab>("monitor");
  const [info, setInfo] = useState<HostInfo | null>(null);
  const [me, setMe] = useState<{ username: string; hostname: string } | null>(null);
  const [dev, setDev] = useState(false);

  useEffect(() => {
    api.info().then(setInfo).catch(() => {});
    api.me().then(setMe).catch(() => {});
    api.state().then((s) => setDev(s.dev_mode)).catch(() => {});
  }, []);

  async function logout() {
    await api.logout().catch(() => {});
    onLogout();
  }

  return (
    <div className="dash">
      <aside className="sidebar">
        <div className="brand">
          <div className="dot" />
          <h1 style={{ fontSize: 17 }}>RaspiManager</h1>
        </div>

        {TABS.map((t) => (
          <button
            key={t.id}
            className={`nav-item ${tab === t.id ? "active" : ""}`}
            onClick={() => setTab(t.id)}
          >
            <span className="ico">{t.ico}</span>
            {t.label}
          </button>
        ))}

        <div className="spacer" />

        {dev && (
          <div style={{ margin: "0 6px 10px" }}>
            <span className="badge dev">DEV MODE</span>
          </div>
        )}
        <div className="user-chip">
          <b>{me?.username ?? "—"}</b>
          {info?.hostname ?? me?.hostname ?? ""}
        </div>
        <button className="nav-item" onClick={logout}>
          <span className="ico">⏻</span>
          Sign out
        </button>
      </aside>

      <main className="main">
        <div className="page-head">
          <h2>{TABS.find((t) => t.id === tab)?.label}</h2>
          {info && (
            <div className="meta">
              {info.model} · {info.os}
            </div>
          )}
        </div>

        {tab === "monitor" && <SystemMonitor info={info} />}
        {tab === "terminal" && <Terminal />}
        {tab === "services" && <Services />}
        {tab === "logs" && <Logs />}
        {tab === "gpio" && <Gpio />}
        {tab === "connection" && <Connection />}
      </main>
    </div>
  );
}
