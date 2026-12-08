#pragma once

#include <string>

namespace tx {

// A dropped connection keeps its tab and all prior output. On Enter we reconnect
// in place. Whether the in-memory password is reused depends solely on the
// explicit "save password" choice made when the session was created:
//   - savePassword == true  -> reuse the (decrypted) stored password silently.
//   - savePassword == false -> never reuse; clear it so the auth-failure path
//                              prompts again inside the same terminal.
inline bool reusePasswordOnReconnect(bool savePassword) {
    return savePassword;
}

// Status label shown on a link-lost tab. The tab keeps rendering its buffer.
inline std::string linkLostStatus() {
    return "连接中断 · 按回车重连";
}

// Message appended to the retained terminal buffer when the link drops.
inline std::string linkLostNotice() {
    return "[TermX] 连接已中断，网络恢复后按回车在此标签重连";
}

} // namespace tx
