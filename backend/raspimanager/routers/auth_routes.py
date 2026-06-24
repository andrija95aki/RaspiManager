"""Login / logout / session check for the dashboard."""
from __future__ import annotations

from fastapi import APIRouter, Depends, HTTPException, Response
from pydantic import BaseModel

from .. import auth, state as state_mod

router = APIRouter(prefix="/api/auth", tags=["auth"])


class LoginBody(BaseModel):
    username: str
    password: str


@router.post("/login")
def login(body: LoginBody, response: Response) -> dict:
    if not auth.authenticate(body.username, body.password):
        raise HTTPException(status_code=401, detail="Invalid username or password")
    token = auth.issue_session(body.username)
    response.set_cookie(
        auth.COOKIE_NAME,
        token,
        max_age=auth.SESSION_MAX_AGE,
        httponly=True,
        samesite="lax",
    )
    return {"ok": True, "username": body.username}


@router.post("/logout")
def logout(response: Response) -> dict:
    response.delete_cookie(auth.COOKIE_NAME)
    return {"ok": True}


@router.get("/me")
def me(user: str = Depends(auth.require_user)) -> dict:
    return {"username": user, "hostname": state_mod.load().hostname}
