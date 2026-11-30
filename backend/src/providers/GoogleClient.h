// The OAuth client this build signs in to Google with.
//
// Google identifies an application by its OAuth client, not by the user, so
// a published build ships one client that the maintainers registered in
// Google Cloud (type "Desktop app", Google Calendar API enabled). Users then
// only press "Sign in with Google". Installed-application client secrets are
// not confidential (RFC 8252 §8.5; Google's own documentation says the same),
// which is why every desktop mail and calendar client embeds theirs.
//
// Leave these empty in the source tree until the project's client exists.
// At runtime the client can also come from (first match wins):
//   1. OMARCHY_CALENDARS_GOOGLE_CLIENT_ID / OMARCHY_CALENDARS_GOOGLE_CLIENT_SECRET
//   2. $XDG_CONFIG_HOME/omarchy-calendars/google-client.json
//      {"client_id": "...apps.googleusercontent.com", "client_secret": "..."}
//   3. the constants below
// See docs/google-oauth-client.md.
#pragma once

namespace oc::google {

inline constexpr const char* kBuiltinClientId = "";
inline constexpr const char* kBuiltinClientSecret = "";

}  // namespace oc::google
