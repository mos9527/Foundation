local gui = require("foundation.editor.ui")
local selected, layer, tab = 1, 1, "tree"
local draft, warning, identity, pan, drag
local function unique(rows, key, prefix)
    local used, i = {}, 1
    for _, r in ipairs(rows) do if r[key] then used[r[key]] = true end end
    while used[prefix .. i] do i = i + 1 end
    return prefix .. i
end

local function label(row)
    return (row.name ~= "" and row.name or "Unnamed") .. "  #" .. row.id
end

local function choose(ui, items, title, target, width)
    local labels, index = {}, nil
    for i, row in ipairs(items) do
        labels[i] = label(row)
        if row.id == target then index = i end
    end
    if not index then
        index = #labels + 1
        labels[index] = "Missing  #" .. target
    end
    local next, changed = ui:combo(title, labels, index, width)
    return changed and items[next].id or target, changed
end

-- The document stores pre-order. Derive positions and effective weights without saving layout state.
local function layout(tree)
    local rows, leaves, depth, i = {}, 0, 0, 0
    local function visit(level, weight)
        i = i + 1
        local n = tree[i]
        local r = {index=i, level=level, weight=weight}
        rows[i], depth = r, math.max(depth, level)
        if n.parameter then
            r.a = visit(level + 1, weight * (1 - n.value))
            r.b = visit(level + 1, weight * n.value)
            r.y = (r.a.y + r.b.y) / 2
        else
            r.y, leaves = leaves, leaves + 1
        end
        r.last = i
        return r
    end
    visit(0, 1)
    return rows, leaves, depth
end

local function graph(c, rows, leaves, depth, tree, clips)
    local w, h = c:size()
    local p = c:pointer()
    local dx = math.max(158, math.min(215, (w - 160) / math.max(1, depth)))
    local dy = math.max(64, math.min(98, (h - 24) / leaves))
    local extraX, extraY = math.max(0, depth*dx+160-w), math.max(0, leaves*dy+20-h)
    if p.pressed then drag = {x=p.x,y=p.y,px=pan.x,py=pan.y} end
    if p.cancelled then drag = nil end
    if drag and p.dragging then
        pan.x, pan.y = drag.px + p.x - drag.x, drag.py + p.y - drag.y
        drag.moved = true
    end
    pan.y = math.min(0, math.max(-extraY, pan.y + p.wheel * 42))
    pan.x = math.min(0, math.max(-extraX, pan.x + p.wheel_x * 42))
    local x0 = math.max(12, (w - depth*dx - 136)/2) + pan.x
    local y0 = math.max(10, (h - leaves*dy)/2) + pan.y
    c:rect_filled(0, 0, w, h, "FrameBg", 5)
    for _, r in ipairs(rows) do
        r.x, r.top = x0 + (depth - r.level)*dx, y0 + (r.y+.5)*dy - 24
    end
    for _, r in ipairs(rows) do
        if r.a then
            for side, child in ipairs({r.a, r.b}) do
                local x, y, u, v = child.x+136, child.top+24, r.x, r.top+24
                local mid = (x+u)/2
                c:bezier(x,y,mid,y,mid,v,u,v,child.weight > 0 and "CheckMark" or "TextDisabled",1+3*child.weight)
                c:text(x+5,y-19,side == 1 and "A" or "B","TextDisabled")
            end
        end
    end
    for i, r in ipairs(rows) do
        local x, y, n = r.x, r.top, tree[i]
        if x < w and x+136 > 0 and y < h and y+48 > 0 then
            local hot = c:hit_test(x,y,136,48)
            if p.released and drag and not drag.moved and hot then selected = i end
            c:rect_filled(x,y,136,48,hot and "HeaderHovered" or "WindowBg",5)
            c:rect(x,y,136,48,i == selected and "CheckMark" or "Border",5,i == selected and 2 or 1)
            c:clip(x+6,y,124,24,function()
                c:text(x+7,y+4,n.parameter or clips[n.clip] or "Missing clip","Text")
            end)
            local caption = n.parameter and string.format("B  %.0f%%",n.value*100) or "Clip"
            c:text(x+7,y+24,caption,"TextDisabled")
            c:text(x+86,y+24,string.format("%.0f%%",100*r.weight),"CheckMark")
            if r.weight > 0 then c:rect_filled(x+4,y+44,128*r.weight,2,"CheckMark") end
        end
    end
    if not p.down then drag = nil end
end

local function drawTree(ui, s, change)
    local t = s.tree
    if #t == 0 then
        ui:text("The initial clip drives this Animator. Create a tree to blend clips instead.")
        if #s.clips > 0 and ui:button("Create blend tree") then
            t[1], t[2], t[3] = {parameter="Blend1",value=.5}, {clip=s.clips[1].id}, {clip=(s.clips[2] or s.clips[1]).id}
            selected = 1
            change()
        end
        return
    end
    local rows, leaves, depth = layout(t)
    local names = {}
    for _, v in ipairs(s.clips) do names[v.id] = v.name ~= "" and v.name or label(v) end
    ui:row(function()
        ui:text("Select a node to edit   /   Drag to pan")
        if ui:button("Center") then pan = {x=0,y=0} end
        if ui:button("Use initial clip") then s.tree = {} change() end
    end)
    if #s.tree == 0 then return end
    ui:canvas("blend.tree", {height=math.min(360, math.max(190, leaves*74+20))},
        function(c) graph(c,rows,leaves,depth,t,names) end)
    selected = math.min(selected, #t)
    local n, r = t[selected], rows[selected]
    ui:with_id("node"..selected, function()
        if n.parameter then
            local name, edit = ui:input_text("Parameter", n.parameter)
            if edit then n.parameter = name change() end
            local v, moved = ui:slider_number("A to B",n.value,0,1)
            if moved then n.value = v change() end
            ui:row(function()
                local function keep(child)
                    local subtree = {}
                    for i = child.index,child.last do subtree[#subtree+1] = t[i] end
                    for i = r.last, selected,-1 do table.remove(t,i) end
                    for i = #subtree,1,-1 do table.insert(t,selected,subtree[i]) end
                    change()
                end
                if ui:button("Keep A") then keep(r.a) end
                if ui:button("Keep B") then keep(r.b) end
                if ui:button("Swap A / B") then
                    local count = r.a.last-r.a.index+1
                    for _ = 1,count do table.insert(t,r.last,table.remove(t,selected+1)) end
                    change()
                end
            end)
        else
            local id, edit = choose(ui,s.clips,"Motion",n.clip)
            if edit then n.clip = id change() end
            if #t < 63 and ui:button("Split into two motions") then
                table.insert(t,selected,{parameter=unique(t,"parameter","Blend"),value=.5})
                table.insert(t,selected+2,{clip=n.clip})
                change()
            end
        end
    end)
end

local function drawLayers(ui, s, change)
    local layers = s.layers
    ui:text("Layers run from top to bottom, in phase with the base motion.")
    ui:row(function()
        if #s.clips > 0 and #layers < 32 and ui:button("Add layer") then
            layer = #layers + 1
            layers[layer] = {name=unique(layers,"name","Layer"), clip=s.clips[1].id,
                             weight=1, additive=true, first_frame=false, mask={}}
            change()
        end
        if #layers == 0 then return end
        layer = math.min(layer,#layers)
        local names = {}
        for i,l in ipairs(layers) do names[i] = i .. "  " .. l.name end
        layer = ui:combo("##layers",names,layer,180)
        local function shift(i)
            layers[i], layers[layer] = layers[layer],layers[i]
            layer = i
            change()
        end
        if layer > 1 and ui:button("Up") then shift(layer-1) end
        if layer < #layers and ui:button("Down") then shift(layer+1) end
        if ui:button("Remove layer") then table.remove(layers,layer) layer = 1 change() end
    end)
    local l = layers[layer]
    if not l then return end
    local function set(row, field, v, changed)
        if changed then row[field] = v change() end
    end
    ui:with_id("layer"..layer,function()
        set(l,"name",ui:input_text("Layer name",l.name))
        set(l,"clip",choose(ui,s.clips,"Motion",l.clip))
        set(l,"weight",ui:slider_number("Weight",l.weight,0,1))
        local mode, edit = ui:combo("Mode",{"Override","Additive"}, l.additive and 2 or 1)
        if edit then l.additive = mode == 2 change() end
        if l.additive then
            local ref, changed = ui:combo("Reference",{"Rest pose","First frame"},l.first_frame and 2 or 1)
            if changed then l.first_frame = ref == 2 change() end
        end
        ui:separator()
        ui:text(#l.mask == 0 and "Bone mask    /    All channels" or "Bone mask    /    Unlisted bones have zero weight unless inherited")
        local used, free = {}, nil
        for _, b in ipairs(l.mask) do used[b.bone] = true end
        for _, b in ipairs(s.bones) do if not used[b.id] then free = b.id break end end
        if free and ui:button("Add bone") then
            table.insert(l.mask,{bone=free,weight=1,children=true})
            change()
        end
        local remove
        for i,b in ipairs(l.mask) do
            ui:with_id("bone"..i,function()
                ui:row(function()
                    set(b,"bone",ui:object_picker("##bone",b.bone,{candidates=s.bones,width=174}))
                    set(b,"weight",ui:slider_number("##weight",b.weight,0,1,114))
                    set(b,"children",ui:checkbox("Children",b.children))
                    if ui:button("Remove") then remove = i end
                end)
            end)
        end
        if remove then table.remove(l.mask,remove) change() end
    end)
end

local constraint = 1
local function drawIK(ui, s, change, object)
    local rows, tips = s.ik, {}
    for _, bone in ipairs(s.bones) do
        if bone.upper then tips[#tips+1] = bone end
    end
    local function add(axis)
        constraint = #rows+1
        local joint = (axis == 0 and tips or s.bones)[1]
        local target = 0
        for _, node in ipairs(object:mixer(true).nodes) do
            if node.id ~= joint.id then target = node.id break end
        end
        rows[constraint] = {name=unique(rows,"name",axis==0 and "Reach" or "Aim"),
            joint=joint.id, target=target, pole=0, axis=axis, weight=1}
        change()
    end
    ui:text("Constraints solve in order after animation. Targets use world positions.")
    ui:row(function()
        if #tips > 0 and #rows < 64 and ui:button("Add two-bone IK") then add(0) end
        if #s.bones > 0 and #rows < 64 and ui:button("Add aim") then add(5) end
        if #rows == 0 then return end
        constraint = math.min(constraint,#rows)
        local labels = {}
        for i,r in ipairs(rows) do labels[i] = i .. "  " .. r.name end
        constraint = ui:combo("##constraint",labels,constraint,165)
        local function shift(i)
            rows[i],rows[constraint] = rows[constraint],rows[i]
            constraint = i
            change()
        end
        if constraint > 1 and ui:button("Earlier") then shift(constraint-1) end
        if constraint < #rows and ui:button("Later") then shift(constraint+1) end
        if ui:button("Remove") then table.remove(rows,constraint) constraint=1 change() end
    end)
    if #tips == 0 then ui:text("Two-bone IK needs three consecutive joints.") end
    local k = rows[constraint]
    if not k then return end
    local function set(field,v,changed)
        if changed then k[field]=v change() end
    end
    ui:with_id("ik"..constraint,function()
        set("name",ui:input_text("Constraint name",k.name))
        if k.axis == 0 then
            set("joint",ui:object_picker("Tip joint",k.joint,{candidates=tips}))
            for _, tip in ipairs(tips) do
                if tip.id == k.joint then ui:text(tip.upper .. "  /  " .. tip.middle .. "  /  " .. tip.name) end
            end
            set("pole",ui:object_picker("Pole",k.pole,{none="Automatic"}))
        else
            set("joint",ui:object_picker("Aim joint",k.joint,{candidates=s.bones}))
            set("axis",ui:combo("Local axis",{"+X","-X","+Y","-Y","+Z","-Z"},k.axis))
        end
        set("target",ui:object_picker("Target",k.target))
        set("weight",ui:slider_number("Weight",k.weight,0,1))
    end)
    ui:text("Select a rig or target with script gizmos enabled to see the solve.")
end

local editor = require("foundation.editor")
editor.gizmo("animator.ik",function(ctx,g)
    local ghost, solved = {.7,.74,.8,.45}, {.16,.84,1,.95}
    local goal, errorColor, pole = {.24,1,.45,1}, {1,.25,.18,1}, {1,.78,.15,.9}
    for _, k in ipairs(g:ik()) do
        if k.elbow then
            g:polyline({k.root,k.before_elbow,k.before},ghost)
            g:polyline({k.root,k.elbow,k.tip},solved)
            if k.pole then g:polyline({k.elbow,k.pole},pole) end
        else
            g:polyline({k.root,k.before},ghost)
            g:polyline({k.root,k.tip},solved)
        end
        local size, gap = 0, 0
        for i = 1,3 do
            size = size + (k.root[i]-k.tip[i])^2
            gap = gap + (k.target[i]-k.tip[i])^2
        end
        size = math.max(.005,math.sqrt(size)*.035)
        if gap > 1e-10 then g:polyline({k.tip,k.target},k.reachable and ghost or errorColor) end
        for i = 1,3 do
            local p = k.target
            local a,b = {p[1],p[2],p[3]}, {p[1],p[2],p[3]}
            a[i],b[i] = a[i]-size,b[i]+size
            g:polyline({a,b},k.reachable and goal or errorColor)
        end
    end
end)

gui.panel("animator.mixer", "Animator", function(ctx,ui)
    local saved = ctx.object and ctx.object:mixer()
    if not saved then ui:text("Select a node with an Animator component.") return end
    local key = saved.generation .. "/" .. saved.id
    if identity ~= key then
        identity, selected, layer, draft, warning, drag, pan = key,1,1,nil,nil,nil,{x=0,y=0}
    end
    ui:row(function()
        if ui:button("Blend Tree",104,tab=="tree") then tab = "tree" end
        if ui:button("Layers",84,tab=="layers") then tab = "layers" end
        if ui:button("IK",55,tab=="ik") then tab = "ik" end
        ui:text(saved.name)
    end)
    ui:separator()
    local s = draft or saved
    s.clips, s.bones = saved.clips, saved.bones
    if tab ~= "ik" and #s.clips == 0 then ui:text("Bind an animation clip to this rig in Assets.") end
    local function change() draft = s warning = nil end
    ui:disabled(ctx.read_only,function()
        if tab == "tree" then drawTree(ui,s,change)
        elseif tab == "ik" then drawIK(ui,s,change,ctx.object)
        else drawLayers(ui,s,change) end
        if draft then
            ui:separator()
            ui:row(function()
                if ui:button("Apply") then
                    local ok, err = pcall(function()
                        ctx.document:edit("Edit Animator",function(tx) tx:set_mixer(ctx.object,draft) end)
                    end)
                    if ok then draft,warning = nil,nil else warning = err end
                end
                if ui:button("Revert") then draft,warning = nil,nil end
                ui:text("Apply before changing selection.")
            end)
            if warning then ui:text(warning) end
        end
    end)
end)
