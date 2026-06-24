import { useEffect, useState } from "react";
import { api, type ConnectionInfo, type HostInfo } from "../../api";

function CopyRow({ value }: { value: string }) {
  const [copied, setCopied] = useState(false);
  return (
    <div className="code-row">
      <code>{value}</code>
      <button
        className="copy-btn ghost"
        onClick={async () => {
          try {
            await navigator.clipboard.writeText(value);
            setCopied(true);
            setTimeout(() => setCopied(false), 1200);
          } catch {
            /* clipboard unavailable */
          }
        }}
      >
        {copied ? "✓" : "Copy"}
      </button>
    </div>
  );
}

export function Connection() {
  const [conn, setConn] = useState<ConnectionInfo | null>(null);
  const [info, setInfo] = useState<HostInfo | null>(null);

  useEffect(() => {
    api.connection().then(setConn).catch(() => {});
    api.info().then(setInfo).catch(() => {});
  }, []);

  if (!conn) return <div className="hint">Loading connection details…</div>;

  return (
    <div className="conn-grid">
      <div className="card conn-card">
        <h4>🔐 SSH access</h4>
        <p className="desc">Open a terminal on your computer and connect:</p>
        <CopyRow value={conn.ssh_command} />
        <div style={{ marginTop: 14 }}>
          <div className="kv"><span className="k">User</span><span className="v">{conn.username}</span></div>
          <div className="kv"><span className="k">Hostname</span><span className="v">{conn.hostname}</span></div>
          <div className="kv"><span className="k">IP address</span><span className="v">{conn.ip ?? "—"}</span></div>
          <div className="kv"><span className="k">mDNS</span><span className="v">{conn.mdns}</span></div>
        </div>
      </div>

      <div className="card conn-card">
        <h4>🧩 VS Code Remote-SSH</h4>
        <p className="desc">
          Install the <b>Remote - SSH</b> extension, then add this host (⌘⇧P →
          “Remote-SSH: Connect to Host”):
        </p>
        <CopyRow value={conn.vscode_host} />
        <p className="desc" style={{ marginTop: 14 }}>Or open directly with this link:</p>
        <CopyRow value={conn.vscode_uri} />
        <a
          href={conn.vscode_uri}
          className="copy-btn"
          style={{ display: "inline-block", marginTop: 12, background: "var(--surface-2)", padding: "8px 14px", borderRadius: 9 }}
        >
          Open in VS Code →
        </a>
      </div>

      {info && (
        <div className="card conn-card">
          <h4>🖥️ Device</h4>
          <p className="desc">Hardware and OS details.</p>
          <div className="kv"><span className="k">Model</span><span className="v">{info.model}</span></div>
          <div className="kv"><span className="k">OS</span><span className="v">{info.os}</span></div>
          <div className="kv"><span className="k">Kernel</span><span className="v">{info.kernel}</span></div>
          {Object.entries(info.addresses).map(([iface, ips]) => (
            <div className="kv" key={iface}>
              <span className="k">{iface}</span>
              <span className="v">{ips.join(", ")}</span>
            </div>
          ))}
        </div>
      )}
    </div>
  );
}
