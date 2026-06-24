import { useEffect, useRef, useState } from "react";
import { Terminal as XTerm } from "@xterm/xterm";
import { FitAddon } from "@xterm/addon-fit";
import { wsUrl } from "../../api";

// Full bash session in the browser: keystrokes → PTY, output → screen.
export function Terminal() {
  const hostRef = useRef<HTMLDivElement>(null);
  const [connected, setConnected] = useState(false);

  useEffect(() => {
    const host = hostRef.current;
    if (!host) return;

    const term = new XTerm({
      fontFamily: '"SF Mono", "JetBrains Mono", Menlo, monospace',
      fontSize: 13,
      cursorBlink: true,
      theme: {
        background: "#0a0c11",
        foreground: "#e8ecf4",
        cursor: "#e5275f",
        selectionBackground: "#2b3242",
        brightBlack: "#6b7488",
      },
    });
    const fit = new FitAddon();
    term.loadAddon(fit);
    term.open(host);
    fit.fit();

    const ws = new WebSocket(wsUrl("/api/terminal/ws"));

    ws.onopen = () => {
      setConnected(true);
      ws.send(JSON.stringify({ type: "resize", cols: term.cols, rows: term.rows }));
    };
    ws.onmessage = (e) => term.write(e.data);
    ws.onclose = (e) => {
      setConnected(false);
      const reason = e.code === 4401 ? "session expired — please reload" : "disconnected";
      term.write(`\r\n\x1b[2m[ ${reason} ]\x1b[0m\r\n`);
    };

    term.onData((data) => {
      if (ws.readyState === WebSocket.OPEN) {
        ws.send(JSON.stringify({ type: "input", data }));
      }
    });

    const sendResize = () => {
      fit.fit();
      if (ws.readyState === WebSocket.OPEN) {
        ws.send(JSON.stringify({ type: "resize", cols: term.cols, rows: term.rows }));
      }
    };
    const ro = new ResizeObserver(sendResize);
    ro.observe(host);
    window.addEventListener("resize", sendResize);
    term.focus();

    return () => {
      ro.disconnect();
      window.removeEventListener("resize", sendResize);
      ws.close();
      term.dispose();
    };
  }, []);

  return (
    <div className="term-wrap">
      <div className="term-bar">
        <span className="dots"><i /><i /><i /></span>
        <span className="title">bash — RaspiManager</span>
        <span className={`status ${connected ? "live" : ""}`}>
          {connected ? "● connected" : "○ offline"}
        </span>
      </div>
      <div className="term-host" ref={hostRef} />
    </div>
  );
}
