local grid = require("Shift.Grid")
local socket = {fields = {label = "Lights"}}

function socket:powered()
    return grid.supply == self
end

function socket:toggle()
    return grid.toggle(self)
end

return socket
