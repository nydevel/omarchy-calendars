# Google OAuth client

Google identifies the *application* signing in, not the user. That is why Thunderbird, Evolution and GNOME Online Accounts each ship an OAuth client that their maintainers registered once. Omarchy Calendars works the same way:

- **Published builds** embed the project's client in `backend/src/providers/GoogleClient.h`. Users only press *Sign in*.
- **Development, or until that client exists:** register a client yourself, as described below.

For installed applications, Google's documentation and RFC 8252 §8.5 both say the "client secret" of a Desktop client is not confidential. Embedding it in open source is normal. The protection comes from PKCE and from the redirect going only to `127.0.0.1`.

## Create a client (about five minutes)

1. Open <https://console.cloud.google.com/>, create a project (e.g. "Omarchy Calendars").
2. **APIs & Services → Library**: enable **Google Calendar API**.
3. **APIs & Services → OAuth consent screen** (Google Auth Platform):
   - User type **External**; app name, support e-mail, developer e-mail.
   - **Data access → Add scopes**:
     - `https://www.googleapis.com/auth/calendar.events`
     - `https://www.googleapis.com/auth/calendar.calendarlist.readonly`
   - **Audience**: add your Google account as a test user, or press **Publish app** (see below).
4. **Clients → Create client → Application type: Desktop app.** Download the JSON.
5. Save it as `~/.config/omarchy-calendars/google-client.json`, with mode `600`. Google's downloaded file can be used as is:

   ```json
   {"installed": {"client_id": "….apps.googleusercontent.com", "client_secret": "…"}}
   ```

   Alternatively, set `OMARCHY_CALENDARS_GOOGLE_CLIENT_ID` and `OMARCHY_CALENDARS_GOOGLE_CLIENT_SECRET`.
6. Open the calendar, choose **⚙ → Sign in** under Google Calendar, and approve **both** calendar permissions on the consent page.

`./run.sh status` shows `"googleClient": "file"` once the client is picked up.

## Testing vs. In production

- **Testing**:
  - only listed test users can sign in;
  - Google expires refresh tokens after **7 days**, so you have to sign in again weekly.
- **In production** (press *Publish app*; no review is needed to do this):
  - anyone can sign in, and tokens do not expire after a week;
  - until the app is verified, Google shows an "unverified app" warning (*Advanced → Go to …*) and allows at most 100 users in total.

For personal use, publishing without verification is enough.

## Shipping a client with the plugin

Before a public release, the maintainers:

1. **Register the client** in a project owned by the maintainers, as described above.
2. **Pass Google's verification** for the two scopes. Both are *sensitive*, not *restricted*, so no paid security assessment is required. Google needs:
   - a verified home page on a domain you own (GitHub Pages works);
   - a privacy policy;
   - a short demo video of the consent flow;
   - a justification for each scope.
3. **Fill in `kBuiltinClientId` and `kBuiltinClientSecret`** in `backend/src/providers/GoogleClient.h`.

Resolution order at runtime:
1. environment variables;
2. `google-client.json`;
3. built-in constants.

Users can therefore always override the built-in client with their own.

Do not reuse another application's client ID: it violates Google's terms, and Google can revoke it.
