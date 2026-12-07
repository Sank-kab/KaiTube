# YouTube account login — TV Device Code & Firefox SD Cookie guide

KaiTube 1.1.0 supports two ways to connect your YouTube account:

1. **In-App YouTube TV Login (QR / Code)** — recommended, requires no PC file transfer.
2. **Firefox SD Cookie Import** — fallback method using `/switch/kaitube_native_auth.txt`.

Session tokens and cookies are account credentials. Keep them on your own PC and SD. Never upload them to GitHub, Discord, screenshots, or issue reports. KaiTube contains **no hardcoded Google OAuth client IDs or client secrets** and never asks for your Google password.

---

## Option A: In-App YouTube TV Login (QR / Code)

1. Open **Settings → Account → YouTube account**.
2. Choose **Sign in with YouTube TV (QR / Code)**.
3. KaiTube discovers YouTube TV's public web OAuth client dynamically at runtime (or uses your own optional `/switch/kaitube_oauth_client.json`) and displays a **QR code**, verification URL, and activation code.
4. Scan the QR code with your phone (or open the URL in a browser on your PC/phone), enter the activation code, and approve sign-in.
5. KaiTube automatically saves the OAuth session to `/switch/kaitube_native_session.json`, refreshes access tokens automatically when needed, invalidates caches, and reloads the UI with your personalized Home, Subscriptions, History, Watch Later, Liked Videos, and Playlists.

If automatic TV OAuth client discovery is unavailable on your network, you can optionally supply your own Google Cloud TV / Limited-Input OAuth client ID & secret directly in the login screen (**Custom OAuth credentials**) or in `/switch/kaitube_oauth_client.json` (`{"client_id":"...","client_secret":"..."}`).

---

## Option B: Firefox SD Cookie Import

### 1. Prepare a clean browser session

1. On your PC open a **new Firefox private window**.
2. Visit https://www.youtube.com and sign in to **one intended account**. Select the intended YouTube channel if the account has several.
3. Complete any Google prompts and YouTube consent screens in the browser. Verify that Home and Subscriptions show the expected content.
4. After checking the account, navigate in the same tab to `https://www.youtube.com/robots.txt`; make it the only private tab. Export the cookies as described below, then close the private window **without signing out**. Do not use that exported session in the browser again. YouTube can rotate account cookies on open tabs; leaving the original tab active can make exported copies stop working. This follows [yt-dlp's YouTube cookie guidance](https://github.com/yt-dlp/yt-dlp/wiki/Extractors#exporting-youtube-cookies). It improves export stability but does not guarantee indefinite validity.

A fresh private session with a single account solved the wrong-account/session problem during developer testing. KaiTube sends account index 0 for cookie sessions; importing a multi-account session may select a different profile than expected.

### 2. Copy cookies without installing an extension

1. In that private `youtube.com/robots.txt` tab press **Ctrl+Shift+E** to open Firefox Network tools.
2. Reload the page with **Ctrl+R**.
3. Select the `www.youtube.com/robots.txt` document request. Check its URL and that the request carries the signed-in session cookies.
4. In **Headers → Request headers**, locate **Cookie**. Use the raw-header view if needed.
5. Copy **only the complete value** of Cookie. Do not copy the whole request, Response headers, Set-Cookie, Authorization, or unrelated browser storage. Do not insert line breaks. Visual wrapping is fine; the saved value must be one line.
6. Close the private window without logging out after copying the value. Do not revisit YouTube in that exported session. Save as UTF-8 plain text named **`kaitube_native_auth.txt`**. Check that the name is not `.txt.txt`. The file should resemble `NAME=value; OTHER_NAME=value` (those are placeholders, not working credentials).

Alternatively import Netscape `cookies.txt` content or supported JSON (`cookie_header`, `cookie`, `cookies` array, or a top-level cookie array). The filename on SD is still `kaitube_native_auth.txt`. An export must include the actual signed-in YouTube session cookies, not just preferences or consent cookies. Third-party export extensions can access your account credentials; they are not required by this guide.

### 3. Import on the Switch

1. Close KaiTube before replacing files on its SD (or transfer over FTP while closed).
2. Copy the file to **`/switch/kaitube_native_auth.txt`**. This is the import file, not the NRO folder or the logs folder.
3. Launch KaiTube 1.1.0. Open **Settings → Account → YouTube account → Import from SD file**.
4. Wait for the explicit import-success notification. A settings row saying **Saved** only means a session exists; it does not prove that this attempt succeeded or that YouTube accepts it.
5. KaiTube automatically refreshes its caches and reloads the UI with your personalized feeds (and offers to delete `/switch/kaitube_native_auth.txt` after successful import).
6. Once the saved session works, make sure `/switch/kaitube_native_auth.txt` is removed from the SD and protect/delete any unnecessary PC copies.

KaiTube stores the active session, unencrypted, in `/switch/kaitube_native_session.json`. Temporary/recovery files may use `.tmp` or `.bak` suffixes. Never share any of these files. Application updates preserve these paths; a working session need not be reimported every time.

## Troubleshooting

| Symptom | What to do |
|---|---|
| Could not discover YouTube TV OAuth client | Check Switch internet connectivity, retry, use **Custom OAuth credentials** (Google Cloud TV/Limited-Input client), or fall back to Option B (SD cookie import). |
| TV login code expired | Choose **New code** in the TV login screen and complete activation before the countdown expires. |
| Cannot open authentication file | Check `/switch/kaitube_native_auth.txt`, spelling, file extension, and destination on the actual SD. |
| Missing SAPISID / invalid cookie header | Re-export the full Cookie request-header value from the signed-in YouTube document. Avoid multiline headers, screenshots, incomplete JSON, or preference-only exports. |
| Cannot save session | Confirm you are running `output/KaiTube-1.1.0.nro`. KaiTube uses atomic `.tmp`/`.bak` writes with SD replacement fallback. Check SD write access/free space; collect `auth-save` diagnostics if it persists. Do not delete the old session as a first step. |
| YouTube rejected the saved session / `logged_out=1` | The request reached YouTube but it treated the session as signed out. Sign in again with TV OAuth or export fresh cookies using the private-window/`robots.txt` procedure above. |
| `logged_out=0` but Home empty/wrong account | Verify the same account/channel has the expected Home on PC. Try TV OAuth or the private single-account cookie method. |
| FileZilla drag-and-drop does nothing | Use FileZilla's local file pane: select the file → right-click → Upload, or use **Option A (In-App YouTube TV Login)** instead. |

For an import or sign-in failure, reproduce it once and collect `app.log` from `/switch/KaiTube-Native/logs/` **before launching the app again**. A new launch rotates the current log; the earlier run can be under `logs/previous/`. Include the exact notification and steps. Review logs for personal data (titles, searches, URLs) before posting. Do not attach authentication/session/OAuth client files.

## Sign out

Choose **Disconnect** in **Settings → Account → YouTube account** and remove any remaining `/switch/kaitube_native_auth.txt` import file. KaiTube clears its local session, invalidates caches, and reloads the UI. This removes KaiTube's local saved session; it does not invalidate every copy of the browser's session. If tokens or cookies were exposed, revoke access or sign out from your Google account's security settings as well.
