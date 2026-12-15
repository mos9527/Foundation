-- One fuse per Play session. The fuse is in a socket or in the operator's hand.
local grid = {round = 0}

function grid.reset(home)
    grid.supply = home
    grid.round = grid.round + 1
end

function grid.toggle(socket)
    if grid.supply and grid.supply ~= socket then return false end
    if grid.supply then grid.supply = nil else grid.supply = socket end
    return true
end

return grid
