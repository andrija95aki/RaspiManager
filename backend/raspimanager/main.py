"""RaspiManager FastAPI application.

Serves:
  - JSON/WS API under /api/*
  - the built frontend SPA (setup wizard + dashboard)
  - captive-portal probe endpoints that nudge client OSes to open the portal
"""
from __future__ import annotations

import asyncio
import logging
from contextlib import asynccontextmanager
from pathlib import Path

from fastapi import FastAPI, Request
from fastapi.responses import (
    FileResponse,
    HTMLResponse,
    PlainTextResponse,
    RedirectResponse,
)
from fastapi.staticfiles import StaticFiles

from . import state as state_mod
from .config import settings
from .routers import (
    auth_routes,
    files,
    torrents,
    gpio,
    logs,
    recovery,
    samba,
    services,
    setup,
    system,
    terminal,
    ytdlp,
)
from .system import watchdog

logging.basicConfig(
    level=logging.DEBUG if settings.dev_mode else logging.INFO,
    format="%(asctime)s %(levelname)s %(name)s: %(message)s",
)
log = logging.getLogger("raspimanager")

# frontend/dist relative to repo root (…/backend/raspimanager/main.py → repo)
FRONTEND_DIST = Path(__file__).resolve().parents[2] / "frontend" / "dist"


@asynccontextmanager
async def lifespan(app: FastAPI):
    """Run the connectivity watchdog for the lifetime of the server."""
    task = None
    if settings.watchdog_enabled:
        task = asyncio.create_task(watchdog.run_forever())
    else:
        log.info("connectivity watchdog disabled")
    try:
        yield
    finally:
        if task is not None:
            task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass


app = FastAPI(title="RaspiManager", version="0.1.0", lifespan=lifespan)

app.include_router(auth_routes.router)
app.include_router(setup.router)
app.include_router(system.router)
app.include_router(terminal.router)
app.include_router(services.router)
app.include_router(logs.router)
app.include_router(gpio.router)
app.include_router(files.router)
app.include_router(torrents.router)
app.include_router(recovery.router)
app.include_router(samba.router)
app.include_router(ytdlp.router)


@app.get("/api/state")
def get_state() -> dict:
    """Drives which view the SPA shows (wizard vs dashboard vs forced reconnect)."""
    st = state_mod.load()
    public = st.public()
    public["dev_mode"] = settings.dev_mode
    # When a provisioned device has lost its saved network, the watchdog raises
    # the fallback AP and we force the reconnect wizard (no dashboard/login).
    public["recovery_mode"] = watchdog.status()["recovery_mode"] or _force_recovery()
    return public


def _force_recovery() -> bool:
    """Dev/manual override so the forced-reconnect wizard can be exercised
    without a real radio (RASPIMANAGER_FORCE_RECOVERY=1)."""
    import os

    return os.environ.get("RASPIMANAGER_FORCE_RECOVERY", "") not in ("", "0", "false")


# --- Captive-portal probe endpoints ---------------------------------------
# Client OSes hit these to detect a captive network. Answering with a redirect
# (or non-204) makes them pop the "Sign in to network" sheet.

_PORTAL_URL = f"http://{settings.ap_address}/"


def _captive_redirect() -> RedirectResponse:
    return RedirectResponse(_PORTAL_URL, status_code=302)


@app.get("/generate_204")
@app.get("/gen_204")
def android_probe():  # Android
    return _captive_redirect()


@app.get("/hotspot-detect.html")
@app.get("/library/test/success.html")
def apple_probe():  # iOS / macOS
    return HTMLResponse(
        f'<html><head><meta http-equiv="refresh" content="0;url={_PORTAL_URL}">'
        f"</head><body>RaspiManager setup</body></html>"
    )


@app.get("/ncsi.txt")
@app.get("/connecttest.txt")
def windows_probe():  # Windows
    return _captive_redirect()


# --- Static frontend + SPA fallback (also the captive catch-all) -----------

if FRONTEND_DIST.exists():
    app.mount(
        "/assets",
        StaticFiles(directory=FRONTEND_DIST / "assets"),
        name="assets",
    )



# Floating "File manager" link injected into the dashboard. It self-reveals only
# when /api/auth/me succeeds (i.e. the user is logged in), so it never shows on
# the login/setup screens. The file-manager page itself also requires a session.
_FILES_LINK = """
<script>
/* Inject "Files" and "Torrents" items into the dashboard's left sidebar (the SPA
   is dist-only, so we add them to the rendered DOM). The sidebar only exists once
   logged in, so they're naturally hidden on the login/setup screens. */
(function(){
  var ITEMS=[
    {id:'rm-files-nav',    icon:'📁', label:'Files',    href:'/files'},
    {id:'rm-torrents-nav', icon:'🧲', label:'Torrents', href:'/torrents'},
    {id:'rm-ytdlp-nav',    icon:'⬇', label:'Download', href:'/ytdlp'}
  ];
  function add(){
    var bar=document.querySelector('aside.sidebar')||document.querySelector('.sidebar');
    if(!bar) return;
    var spacer=bar.querySelector('.spacer');
    ITEMS.forEach(function(it){
      if(document.getElementById(it.id)) return;
      var a=document.createElement('a');
      a.id=it.id; a.className='nav-item'; a.href=it.href;
      a.innerHTML='<span class="ico">'+it.icon+'</span>'+it.label;
      if(spacer) bar.insertBefore(a,spacer); else bar.appendChild(a);
    });
  }
  try{ new MutationObserver(add).observe(document.body,{childList:true,subtree:true}); }catch(e){}
  if(document.readyState!=='loading') add();
  document.addEventListener('DOMContentLoaded', add);
})();
</script>
"""

_SPA_HTML_CACHE = {"html": None}
def _spa_html():
    if _SPA_HTML_CACHE["html"] is None:
        raw = (FRONTEND_DIST / "index.html").read_text()
        _SPA_HTML_CACHE["html"] = raw.replace("</body>", _FILES_LINK + "</body>")
    return _SPA_HTML_CACHE["html"]


@app.get("/{full_path:path}")
def spa(full_path: str, request: Request):
    """Serve the SPA. Unknown hosts (captive clients) also land here and, since
    dnsmasq points every domain at us, they get the portal."""
    index = FRONTEND_DIST / "index.html"
    if index.exists():
        return HTMLResponse(_spa_html())
    # Frontend not built yet (e.g. fresh dev checkout).
    return PlainTextResponse(
        "RaspiManager backend is running, but the frontend has not been built.\n"
        "Run `cd frontend && npm install && npm run build`, or use the Vite dev "
        "server during development.\n",
        status_code=200,
    )
