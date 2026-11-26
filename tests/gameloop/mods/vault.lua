-- vault (host-loaded with HLUA_NOEXPORT): no other script may read its exports; the host can
local balance = 0
function exports.deposit(n) balance = balance + n return balance end
function exports.balance() return balance end
