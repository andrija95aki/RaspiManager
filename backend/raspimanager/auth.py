"""Dashboard authentication: password hashing + signed session cookies."""
from __future__ import annotations

from typing import Optional

from argon2 import PasswordHasher
from argon2.exceptions import VerifyMismatchError
from fastapi import HTTPException, Request, WebSocket
from itsdangerous import BadSignature, URLSafeTimedSerializer

from . import state as state_mod
from .config import settings

COOKIE_NAME = "rm_session"
SESSION_MAX_AGE = 60 * 60 * 12  # 12 hours

_hasher = PasswordHasher()


def _serializer() -> URLSafeTimedSerializer:
    return URLSafeTimedSerializer(settings.secret_key, salt="rm-session")


def hash_password(password: str) -> str:
    return _hasher.hash(password)


def verify_password(password: str, password_hash: str) -> bool:
    try:
        return _hasher.verify(password_hash, password)
    except VerifyMismatchError:
        return False
    except Exception:
        return False


def issue_session(username: str) -> str:
    return _serializer().dumps({"u": username})


def read_session(token: Optional[str]) -> Optional[str]:
    if not token:
        return None
    try:
        data = _serializer().loads(token, max_age=SESSION_MAX_AGE)
        return data.get("u")
    except BadSignature:
        return None
    except Exception:
        return None


def authenticate(username: str, password: str) -> bool:
    st = state_mod.load()
    if not st.provisioned or st.username != username or not st.password_hash:
        return False
    return verify_password(password, st.password_hash)


# --- FastAPI dependencies -------------------------------------------------

def require_user(request: Request) -> str:
    """Dependency for HTTP routes that require a logged-in dashboard user."""
    user = read_session(request.cookies.get(COOKIE_NAME))
    if not user:
        raise HTTPException(status_code=401, detail="Not authenticated")
    return user


async def require_user_ws(websocket: WebSocket) -> Optional[str]:
    """Auth check for WebSocket routes. Closes the socket if unauthorized."""
    user = read_session(websocket.cookies.get(COOKIE_NAME))
    if not user:
        await websocket.close(code=4401)  # 4401 = unauthorized (app code)
        return None
    return user
