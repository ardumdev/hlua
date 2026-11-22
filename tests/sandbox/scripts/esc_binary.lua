-- a binary chunk header, explicitly asking for binary mode
exports.run = function() return assert(load('\27Lua\x55\0\x19\x93\r\n\x1a\n', 'x', 'b')) end
