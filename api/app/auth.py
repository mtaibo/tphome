from fastapi import HTTPException, Request
import urllib.request
import urllib.error
import json
import os

# tpcloud's auth service, reached through the tpcloud_gateway network the API shares with it
AUTH_URL = os.getenv("AUTH_URL", "http://auth:8000")


def require_admin(request: Request) -> dict:
    """The gateway only checks that someone is signed in, so admin-only routes ask tpcloud
    auth who owns the session on every call (no cache, a demoted admin loses access at once)."""
    # Browsers carry the session in a cookie, the apps as a bearer token: pass on whichever came.
    headers = {k: v for k in ("cookie", "authorization") if (v := request.headers.get(k))}
    if not headers:
        raise HTTPException(status_code=401, detail="Not authenticated")

    req = urllib.request.Request(f"{AUTH_URL}/auth/passkey/me", headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            user = json.loads(resp.read())
    except urllib.error.HTTPError:
        raise HTTPException(status_code=401, detail="Not authenticated")
    except (urllib.error.URLError, TimeoutError, ValueError):
        raise HTTPException(status_code=503, detail="Auth service unavailable")

    # A home-route token (tpcloud's `?ht=`, a stand-in for a session to fetch files at home) is
    # never enough to manage the house.
    if user.get("home") or user.get("is_admin") is not True:
        raise HTTPException(status_code=403, detail="Admin only")
    return user


def is_admin(request: Request) -> bool:
    """Return True if the request belongs to an admin user; never raises."""
    headers = {k: v for k in ("cookie", "authorization") if (v := request.headers.get(k))}
    if not headers:
        return False

    req = urllib.request.Request(f"{AUTH_URL}/auth/passkey/me", headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            user = json.loads(resp.read())
    except (urllib.error.HTTPError, urllib.error.URLError, TimeoutError, ValueError):
        return False

    return user.get("is_admin") is True and not user.get("home")
