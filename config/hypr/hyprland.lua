hl.monitor({
    output   = "",
    mode     = "preferred",
    position = "auto",
    scale    = 1,
})

local terminal = "kitty"
local menu     = "fuzzel"
local files    = "thunar"
local browser  = "chromium"
local mainMod  = "SUPER"
local home     = os.getenv("HOME") or ""
local bin      = home .. "/.local/bin/"
local drawer   = (io.open(bin .. "app-drawer", "r") and (bin .. "app-drawer") or menu)

hl.on("hyprland.start", function ()
    hl.exec_cmd("waybar")
    hl.exec_cmd(bin .. "wall-cycle")
    hl.exec_cmd("mako")
    hl.exec_cmd("hypridle")
    hl.exec_cmd("wl-paste --type text --watch cliphist store")
    hl.exec_cmd("wl-paste --type image --watch cliphist store")
    hl.exec_cmd("systemctl --user start hyprpolkitagent")
    hl.exec_cmd("udiskie --no-tray")
    hl.exec_cmd(bin .. "hypr-power-watch")
    hl.exec_cmd(bin .. "waybar-audio-mixer --watch")
    hl.exec_cmd(bin .. "touchpad-typing-guard")
end)

hl.env("XCURSOR_SIZE", "24")
hl.env("HYPRCURSOR_SIZE", "24")
hl.env("QT_QPA_PLATFORM", "wayland")
hl.env("MOZ_ENABLE_WAYLAND", "1")
hl.env("LIBVA_DRIVER_NAME", "iHD")
hl.env("ELECTRON_OZONE_PLATFORM_HINT", "auto")

local tree_states = {}
local focus_tick  = 0
local focus_last  = {}

hl.on("window.active", function(win)
    if win and win.address then
        focus_tick = focus_tick + 1
        focus_last[win.address] = focus_tick
    end
end)

local function tree_find(node, addr)
    if not node then return nil end
    if node.kind == "leaf" then
        return node.addr == addr and node or nil
    end
    return tree_find(node.children[1], addr) or tree_find(node.children[2], addr)
end

local function tree_contains(node, addr)
    return tree_find(node, addr) ~= nil
end

local function tree_collect(node, out)
    if not node then return end
    if node.kind == "leaf" then
        out[node.addr] = true
        return
    end
    tree_collect(node.children[1], out)
    tree_collect(node.children[2], out)
end

local function tree_collect_list(node, out)
    if not node then return end
    if node.kind == "leaf" then
        out[#out + 1] = node.addr
        return
    end
    tree_collect_list(node.children[1], out)
    tree_collect_list(node.children[2], out)
end

local function tree_collect_boxes(node, out)
    if not node then return end
    if node.kind == "leaf" then
        if node._box then out[node.addr] = node._box end
        return
    end
    tree_collect_boxes(node.children[1], out)
    tree_collect_boxes(node.children[2], out)
end

local function tree_insert_at(node, anchor_addr, new_leaf, orient, new_first)
    if node.kind == "leaf" then
        if node.addr ~= anchor_addr then return node, false end
        local first  = new_first and new_leaf or node
        local second = new_first and node or new_leaf
        return {
            kind     = "split",
            orient   = orient,
            ratio    = 0.5,
            children = { first, second },
        }, true
    end
    local c1, ok1 = tree_insert_at(node.children[1], anchor_addr, new_leaf, orient, new_first)
    if ok1 then
        node.children[1] = c1
        return node, true
    end
    local c2, ok2 = tree_insert_at(node.children[2], anchor_addr, new_leaf, orient, new_first)
    if ok2 then
        node.children[2] = c2
        return node, true
    end
    return node, false
end

local function split_box(box, orient, ratio)
    if orient == "h" then
        local w1 = box.w * ratio
        return { x = box.x, y = box.y, w = w1, h = box.h },
               { x = box.x + w1, y = box.y, w = box.w - w1, h = box.h }
    else
        local h1 = box.h * ratio
        return { x = box.x, y = box.y, w = box.w, h = h1 },
               { x = box.x, y = box.y + h1, w = box.w, h = box.h - h1 }
    end
end

local function layout_tree(node, box, targets)
    node._box = box
    if node.kind == "leaf" then
        if targets then
            local t = targets[node.addr]
            if t then t:place(box) end
        end
        return
    end
    local b1, b2 = split_box(box, node.orient, node.ratio)
    layout_tree(node.children[1], b1, targets)
    layout_tree(node.children[2], b2, targets)
end

local function record_sides(st, node, area)
    if not node or not area then return end
    if node.kind == "leaf" then
        local b = node._box
        if not b then return end
        local acx = area.x + area.w / 2
        local acy = area.y + area.h / 2
        if b.w < area.w * 0.9 then
            local cx = b.x + b.w / 2
            if math.abs(cx - acx) > 2 then
                st.last_h_side[node.addr] = (cx < acx) and "left" or "right"
            end
        end
        if b.h < area.h * 0.9 then
            local cy = b.y + b.h / 2
            if math.abs(cy - acy) > 2 then
                st.last_v_side[node.addr] = (cy < acy) and "top" or "bottom"
            end
        end
        return
    end
    record_sides(st, node.children[1], area)
    record_sides(st, node.children[2], area)
end

local function normalize_after_prune(node, box, parent_orient)
    if not node or node.kind == "leaf" then return end
    if parent_orient and node.orient == parent_orient then
        local want = (box.w >= box.h) and "h" or "v"
        if node.orient ~= want then
            node.orient = want
        end
    end
    local b1, b2 = split_box(box, node.orient, node.ratio)
    normalize_after_prune(node.children[1], b1, node.orient)
    normalize_after_prune(node.children[2], b2, node.orient)
end

local function tree_state(ws)
    local st = tree_states[ws]
    if not st then
        st = { root = nil, area = nil, last_h_side = {}, last_v_side = {} }
        tree_states[ws] = st
    end
    return st
end

local function sync_tree(st, targets, ws, area)
    local by_addr = {}
    local order   = {}
    for _, t in ipairs(targets) do
        local w = t.window
        if w and w.address then
            by_addr[w.address] = t
            order[#order + 1] = w.address
        end
    end

    local pruned = false

    local function prune(node)
        if not node then return nil, false end
        if node.kind == "leaf" then
            if not by_addr[node.addr] then return nil, true end
            return node, false
        end
        local l, ch1 = prune(node.children[1])
        local r, ch2 = prune(node.children[2])
        if ch1 or ch2 then
            pruned = true
            if not l then return r, true end
            if not r then return l, true end
            node.children[1] = l
            node.children[2] = r
            return node, true
        end
        return node, false
    end

    if st.root then
        st.root = prune(st.root)
        if pruned and st.root then
            normalize_after_prune(st.root, area, nil)
        end
    end

    local existing = {}
    tree_collect(st.root, existing)

    local missing = 0
    for _, addr in ipairs(order) do
        if not existing[addr] then missing = missing + 1 end
    end

    for _, addr in ipairs(order) do
        if not existing[addr] then
            local leaf = { kind = "leaf", addr = addr }
            if not st.root then
                st.root = leaf
            else
                layout_tree(st.root, area, nil)

                local anchor = nil
                local active = hl.get_active_window()
                if active and existing[active.address] then
                    anchor = active.address
                end
                if not anchor then
                    local best = math.huge
                    for _, w in ipairs(hl.get_windows({ workspace = ws })) do
                        if existing[w.address] and w.focus_history_id and w.focus_history_id >= 0 and w.focus_history_id < best then
                            best = w.focus_history_id
                            anchor = w.address
                        end
                    end
                end
                if not anchor then
                    anchor = next(existing)
                end

                local anchor_node = anchor and tree_find(st.root, anchor) or nil
                local box = anchor_node and anchor_node._box or area
                local orient = (box.w >= box.h) and "h" or "v"
                local new_first = false
                local cursor = hl.get_cursor_pos()
                if missing == 1 and cursor then
                    if orient == "h" then
                        new_first = cursor.x < (box.x + box.w / 2)
                    else
                        new_first = cursor.y < (box.y + box.h / 2)
                    end
                end
                st.root = tree_insert_at(st.root, anchor, leaf, orient, new_first)
            end
            existing[addr] = true
            layout_tree(st.root, area, nil)
        end
    end
end

local function is_root_slot(root, addr, side)
    if not root or root.kind ~= "split" then return false end
    local want = (side == "left" or side == "right") and "h" or "v"
    if root.orient ~= want then return false end
    local idx = (side == "left" or side == "top") and 1 or 2
    local c = root.children[idx]
    return c.kind == "leaf" and c.addr == addr
end

local function is_more_recent(a, b, focus_rank)
    local ra = focus_rank[a]
    local rb = focus_rank[b]
    if ra ~= nil and rb ~= nil and ra ~= rb then
        return ra < rb
    elseif ra ~= nil and rb == nil then
        return true
    elseif ra == nil and rb ~= nil then
        return false
    end
    local ta = focus_last[a] or 0
    local tb = focus_last[b] or 0
    return ta > tb
end

local function decide_primary_first(primary, tail, orient, prev_boxes, area, st)
    local pb = prev_boxes[primary]
    if orient == "h" then
        local acx = area.x + area.w / 2
        if pb then
            local pcx = pb.x + pb.w / 2
            if math.abs(pcx - acx) > 2 then
                return pcx < acx
            end
        end
        if st.last_h_side[primary] == "left" then return true end
        if st.last_h_side[primary] == "right" then return false end
        if pb and #tail > 0 then
            local sum, n = 0, 0
            for _, a in ipairs(tail) do
                local tb = prev_boxes[a]
                if tb then
                    sum = sum + (tb.x + tb.w / 2)
                    n = n + 1
                end
            end
            if n > 0 then
                local pcx = pb.x + pb.w / 2
                local avg = sum / n
                if math.abs(pcx - avg) > 2 then
                    return pcx < avg
                end
            end
        end
        return true
    else
        local acy = area.y + area.h / 2
        if pb then
            local pcy = pb.y + pb.h / 2
            if math.abs(pcy - acy) > 2 then
                return pcy < acy
            end
        end
        if st.last_v_side[primary] == "top" then return true end
        if st.last_v_side[primary] == "bottom" then return false end
        if pb and #tail > 0 then
            local sum, n = 0, 0
            for _, a in ipairs(tail) do
                local tb = prev_boxes[a]
                if tb then
                    sum = sum + (tb.y + tb.h / 2)
                    n = n + 1
                end
            end
            if n > 0 then
                local pcy = pb.y + pb.h / 2
                local avg = sum / n
                if math.abs(pcy - avg) > 2 then
                    return pcy < avg
                end
            end
        end
        return true
    end
end

local function order_pair(a, b, orient, prev_boxes, focus_rank)
    local ba = prev_boxes[a]
    local bb = prev_boxes[b]
    if ba and bb then
        local cxa, cya = ba.x + ba.w / 2, ba.y + ba.h / 2
        local cxb, cyb = bb.x + bb.w / 2, bb.y + bb.h / 2
        if orient == "h" then
            if math.abs(cxa - cxb) > 1 then
                if cxa < cxb then return a, b else return b, a end
            elseif math.abs(cya - cyb) > 1 then
                if cya < cyb then return a, b else return b, a end
            end
        else
            if math.abs(cya - cyb) > 1 then
                if cya < cyb then return a, b else return b, a end
            elseif math.abs(cxa - cxb) > 1 then
                if cxa < cxb then return a, b else return b, a end
            end
        end
    end
    if is_more_recent(b, a, focus_rank) then
        return b, a
    end
    return a, b
end

local function build_rest_tree(addrs, box, prev_boxes, focus_rank, area, st)
    if #addrs == 1 then
        return { kind = "leaf", addr = addrs[1] }
    end

    local orient = (box.w >= box.h) and "h" or "v"

    if #addrs == 2 then
        local first_a, second_a = order_pair(addrs[1], addrs[2], orient, prev_boxes, focus_rank)
        return {
            kind     = "split",
            orient   = orient,
            ratio    = 0.5,
            children = {
                { kind = "leaf", addr = first_a },
                { kind = "leaf", addr = second_a },
            },
        }
    end

    local best_idx = 1
    for i = 2, #addrs do
        if is_more_recent(addrs[i], addrs[best_idx], focus_rank) then
            best_idx = i
        end
    end
    local primary = addrs[best_idx]
    local tail = {}
    for i = 1, #addrs do
        if i ~= best_idx then tail[#tail + 1] = addrs[i] end
    end

    local primary_first = decide_primary_first(primary, tail, orient, prev_boxes, area, st)
    local b1, b2 = split_box(box, orient, 0.5)
    local primary_leaf = { kind = "leaf", addr = primary }
    local tail_tree = build_rest_tree(tail, primary_first and b2 or b1, prev_boxes, focus_rank, area, st)

    return {
        kind     = "split",
        orient   = orient,
        ratio    = 0.5,
        children = primary_first and { primary_leaf, tail_tree } or { tail_tree, primary_leaf },
    }
end

local function move_to_slot(st, ws, addr, side, area)
    if not st.root or st.root.kind == "leaf" then return end
    if not tree_find(st.root, addr) then return end

    area = (area and area.w and area.w > 0) and area or st.area
    if not area then return end

    layout_tree(st.root, area, nil)
    record_sides(st, st.root, area)

    local orient = (side == "left" or side == "right") and "h" or "v"
    local want_first = (side == "left" or side == "top")
    local b_first, b_second = split_box(area, orient, 0.5)
    local box_rest = want_first and b_second or b_first
    local want_rest_orient = (box_rest.w >= box_rest.h) and "h" or "v"

    local function rest_orient_ok(node)
        if not node or node.kind == "leaf" then return true end
        return node.orient == want_rest_orient
    end

    if is_root_slot(st.root, addr, side) then
        local other = st.root.children[want_first and 2 or 1]
        if rest_orient_ok(other) then return end
    end

    local root_ratio = 0.5
    if st.root.kind == "split" and st.root.orient == orient then
        local opp_idx = want_first and 2 or 1
        local opp = st.root.children[opp_idx]
        if opp.kind == "leaf" and opp.addr == addr then
            root_ratio = 1 - st.root.ratio
            local other = st.root.children[want_first and 1 or 2]
            if rest_orient_ok(other) then
                st.root = {
                    kind     = "split",
                    orient   = orient,
                    ratio    = root_ratio,
                    children = want_first and { opp, other } or { other, opp },
                }
                return
            end
        end
    end

    local prev_boxes = {}
    tree_collect_boxes(st.root, prev_boxes)

    local all_addrs = {}
    tree_collect_list(st.root, all_addrs)
    local others = {}
    for _, a in ipairs(all_addrs) do
        if a ~= addr then others[#others + 1] = a end
    end
    if #others == 0 then return end

    local focus_rank = {}
    for _, w in ipairs(hl.get_windows({ workspace = ws })) do
        if w.address and w.focus_history_id ~= nil and w.focus_history_id >= 0 then
            focus_rank[w.address] = w.focus_history_id
        end
    end

    local rest = build_rest_tree(others, box_rest, prev_boxes, focus_rank, area, st)
    local leaf = { kind = "leaf", addr = addr }
    st.root = {
        kind     = "split",
        orient   = orient,
        ratio    = root_ratio,
        children = want_first and { leaf, rest } or { rest, leaf },
    }
end

local function resize_tree(st, addr, dir, step)
    if not st.root or st.root.kind ~= "split" then return end
    if not st.root._box and st.area then
        layout_tree(st.root, st.area, nil)
    end
    local axis = (dir == "left" or dir == "right") and "h" or "v"
    local delta = (dir == "right" or dir == "down") and step or -step

    local path = {}
    local node = st.root
    while node and node.kind == "split" do
        path[#path + 1] = node
        if tree_contains(node.children[1], addr) then
            node = node.children[1]
        elseif tree_contains(node.children[2], addr) then
            node = node.children[2]
        else
            break
        end
    end

    for i = #path, 1, -1 do
        local n = path[i]
        if n.orient == axis and n._box then
            local dim = axis == "h" and n._box.w or n._box.h
            if dim > 1 then
                local p = n.ratio + (delta / dim)
                n.ratio = math.max(0.05, math.min(0.95, p))
                return
            end
        end
    end
end

hl.layout.register("tree", {
    recalculate = function(ctx)
        local targets = ctx.targets
        if #targets == 0 then return end

        local ws = nil
        for _, t in ipairs(targets) do
            local w = t.window
            if w and w.workspace then
                ws = w.workspace.id
                break
            end
        end
        if not ws then return end

        local st = tree_state(ws)
        st.area = ctx.area
        sync_tree(st, targets, ws, ctx.area)
        if not st.root then return end

        local by_addr = {}
        for _, t in ipairs(targets) do
            local w = t.window
            if w and w.address then by_addr[w.address] = t end
        end
        layout_tree(st.root, ctx.area, by_addr)
        record_sides(st, st.root, ctx.area)
    end,

    layout_msg = function(ctx, msg)
        local active = hl.get_active_window()
        if not active or active.floating or not active.workspace then return true end
        local ws = active.workspace.id
        if not ws then return true end
        local st = tree_state(ws)
        local addr = active.address
        if not st.root or not tree_find(st.root, addr) then return true end

        local cmd, arg = msg:match("^(%S+)%s*(.*)$")
        if cmd == "place" then
            local side = arg:match("^(%S+)")
            if side ~= "left" and side ~= "right" and side ~= "top" and side ~= "bottom" then
                return true
            end
            move_to_slot(st, ws, addr, side, ctx and ctx.area or st.area)
            return true
        elseif cmd == "resize" then
            local dir, px = arg:match("^(%S+)%s*(%d*)")
            local step = tonumber(px) or 30
            if dir then resize_tree(st, addr, dir, step) end
            return true
        end
        return true
    end,
})

hl.config({
    general = {
        gaps_in     = 1,
        gaps_out    = 2,
        border_size = 1,
        col = {
            active_border   = "rgba(839ca8ff)",
            inactive_border = "rgba(3a444bff)",
        },
        resize_on_border = false,
        allow_tearing    = false,
        layout           = "lua:tree",
    },

    decoration = {
        rounding         = 0,
        active_opacity   = 1.0,
        inactive_opacity = 1.0,
        shadow = { enabled = false },
        blur   = { enabled = false },
    },

    animations = {
        enabled = true,
    },

    dwindle = {
        preserve_split = true,
    },

    misc = {
        force_default_wallpaper  = 0,
        disable_hyprland_logo    = true,
        disable_splash_rendering = true,
        background_color         = 0x181b1e,
    },

    render = {
        direct_scanout = 2,
    },

    input = {
        kb_layout          = "us,ru",
        kb_options         = "grp:alt_shift_toggle",
        numlock_by_default = true,
        follow_mouse       = 1,
        accel_profile = "flat",
        sensitivity   = 0,
        touchpad = {
            natural_scroll       = true,
            tap_to_click     = true,
            disable_while_typing = true,
        },
    },
})

local function detect_touchpad_devices()
    local pads, mice = {}, {}
    local p = io.popen("grep -ihE 'touchpad|synaptics|elan|alps' /sys/class/input/event*/device/name 2>/dev/null || true")
    if p then
        local seen = {}
        for line in p:lines() do
            local clean = line:gsub("^%s+", ""):gsub("%s+$", "")
            if clean ~= "" then
                local hypr_name = clean:lower():gsub("%s+", "-")
                if not seen[hypr_name] then
                    seen[hypr_name] = true
                    pads[#pads + 1] = hypr_name
                    local base = hypr_name:match("^(.-)%-touchpad$")
                    if base then
                        mice[#mice + 1] = base .. "-mouse"
                    end
                end
            end
        end
        p:close()
    end
    return pads, mice
end

local TOUCHPAD_DEVICES, TOUCHPAD_MOUSE_DEVICES = detect_touchpad_devices()
local touchpad_manual_off = false
local touchpad_typing_off = false
local input_lock_active = false

local function apply_touchpad_state()
    local is_enabled = not (touchpad_manual_off or touchpad_typing_off or input_lock_active)
    local pads = _G.TOUCHPAD_DEVICES or TOUCHPAD_DEVICES
    local mice = _G.TOUCHPAD_MOUSE_DEVICES or TOUCHPAD_MOUSE_DEVICES
    for _, name in ipairs(pads) do
        hl.device({
            name                 = name,
            enabled              = is_enabled,
            sensitivity          = 0.2,
            accel_profile        = "adaptive",
            clickfinger_behavior = true,
            tap_and_drag         = true,
            drag_lock            = 1,
            disable_while_typing = true,
        })
    end
    for _, name in ipairs(mice) do
        hl.device({
            name    = name,
            enabled = is_enabled,
        })
    end
end

function _G.touchpad_set_typing(blocked)
    blocked = not not blocked
    if touchpad_typing_off == blocked then return end
    touchpad_typing_off = blocked
    apply_touchpad_state()
end

function _G.touchpad_toggle_manual()
    touchpad_manual_off = not touchpad_manual_off
    apply_touchpad_state()
    local msg = touchpad_manual_off and "Отключён" or "Включён"
    hl.exec_cmd("notify-send -t 1500 -h string:x-canonical-private-synchronous:touchpad 'Touchpad' '" .. msg .. "'")
end

local function set_input_lock(locked)
    locked = not not locked
    if input_lock_active == locked then return end
    input_lock_active = locked
    apply_touchpad_state()
    if locked then
        hl.dispatch(hl.dsp.submap("input_lock"))
        hl.exec_cmd("notify-send -t 2500 -h string:x-canonical-private-synchronous:input-lock 'Блокировка ввода' 'Клавиатура и тачпад заблокированы (Win + Ё + Esc: снять)'")
    else
        hl.dispatch(hl.dsp.submap("reset"))
        hl.exec_cmd("notify-send -t 2000 -h string:x-canonical-private-synchronous:input-lock 'Блокировка ввода' 'Клавиатура и тачпад разблокированы'")
    end
end

apply_touchpad_state()

hl.window_rule({
    name           = "suppress-maximize",
    match          = { class = ".*" },
    suppress_event = "maximize",
})

hl.layer_rule({
    name    = "no-anim-selection",
    match   = { namespace = "^selection$" },
    no_anim = true,
})

local MAX_WINDOWS_PER_WORKSPACE = 4
local LAST_WORKSPACE = 9

local function count_windows_on_workspace(ws_id)
    local n = 0
    for _, w in ipairs(hl.get_windows({ workspace = ws_id })) do
        if w.mapped then n = n + 1 end
    end
    return n
end

hl.on("window.open", function(win)
    if not win then return end
    local ws = win.workspace
    local ws_id = ws and ws.id
    if not ws_id or ws_id < 1 or ws_id > LAST_WORKSPACE then return end
    if count_windows_on_workspace(ws_id) <= MAX_WINDOWS_PER_WORKSPACE then return end

    local target = nil
    for i = 1, LAST_WORKSPACE do
        local cand = ((ws_id - 1 + i) % LAST_WORKSPACE) + 1
        if count_windows_on_workspace(cand) < MAX_WINDOWS_PER_WORKSPACE then
            target = cand
            break
        end
    end
    target = target or ws_id + 1

    hl.dispatch(hl.dsp.window.move({ window = win, workspace = target }))
    hl.dispatch(hl.dsp.focus({ workspace = target }))
end)

hl.curve("quick", { type = "bezier", points = { {0.15, 0}, {0.1, 1} } })
hl.animation({ leaf = "global",     enabled = true, speed = 3, bezier = "quick" })
hl.animation({ leaf = "windows",    enabled = true, speed = 3, bezier = "quick" })
hl.animation({ leaf = "workspaces", enabled = true, speed = 2, bezier = "quick", style = "fade" })
hl.animation({ leaf = "fade",       enabled = true, speed = 2, bezier = "quick" })

hl.gesture({
    fingers   = 3,
    direction = "horizontal",
    action    = "workspace",
})

hl.bind(mainMod .. " + Return",      hl.dsp.exec_cmd(terminal),                                     { desc = "Terminal" })
hl.bind(mainMod .. " + Q",           hl.dsp.exec_cmd(terminal),                                     { desc = "Terminal" })
hl.bind(mainMod .. " + C",           hl.dsp.window.close(),                                         { desc = "Close window" })
hl.bind(mainMod .. " + D",           hl.dsp.exec_cmd(drawer),           { desc = "App drawer" })
hl.bind(mainMod .. " + space",       hl.dsp.exec_cmd(drawer),           { desc = "App drawer" })
hl.bind(mainMod .. " + R",           hl.dsp.exec_cmd(menu),                                         { desc = "App launcher (fuzzel)" })
hl.bind(mainMod .. " + E",           hl.dsp.exec_cmd(files),                                        { desc = "File manager" })
hl.bind(mainMod .. " + B",           hl.dsp.exec_cmd(browser),                                      { desc = "Browser" })
hl.bind(mainMod .. " + SHIFT + B",   hl.dsp.exec_cmd(bin .. "chromium-incognito"),   { desc = "Browser (incognito)" })
hl.bind(mainMod .. " + V",           hl.dsp.window.float({ action = "toggle" }),                    { desc = "Toggle window floating" })
hl.bind(mainMod .. " + F",           hl.dsp.window.fullscreen({ mode = 0 }),                        { desc = "Full screen" })
hl.bind(mainMod .. " + M",           hl.dsp.exit(),                                                 { desc = "Exit Hyprland" })

hl.bind(mainMod .. " + W",           hl.dsp.exec_cmd(bin .. "wall-cycle"),           { desc = "Next wallpaper" })
hl.bind(mainMod .. " + N",           hl.dsp.exec_cmd(bin .. "night-light-toggle"),   { desc = "Toggle night light" })
hl.bind(mainMod .. " + Escape", function()
    if hl.is_key_down("grave") or hl.is_key_down("Cyrillic_io") then
        set_input_lock(true)
        return
    end
    hl.exec_cmd(bin .. "power-menu")
end, { desc = "Power menu" })
hl.bind(mainMod .. " + code:49 + Escape", function() set_input_lock(true) end, { desc = "Lock keyboard & touchpad (Win + Yo + Esc)" })
hl.bind("CTRL + SHIFT + Escape",     hl.dsp.exec_cmd("resources"),                                  { desc = "System monitor" })
hl.bind(mainMod .. " + ALT + L",     hl.dsp.exec_cmd("hyprlock"),                                   { desc = "Lock system" })
hl.bind(mainMod .. " + SHIFT + V",   hl.dsp.exec_cmd("sh -c 'cliphist list | fuzzel --dmenu --prompt=\"clip> \" | cliphist decode | wl-copy'"), { desc = "Clipboard history" })

hl.bind(mainMod .. " + SHIFT + S",     hl.dsp.exec_cmd(bin .. "screenshot"),         { desc = "Screenshot" })
hl.bind(mainMod .. " + SHIFT + slash", hl.dsp.exec_cmd(bin .. "keybindings-menu"),   { desc = "Show keybindings" })

hl.bind(mainMod .. " + left",  hl.dsp.focus({ direction = "left" }),  { desc = "Focus left" })
hl.bind(mainMod .. " + right", hl.dsp.focus({ direction = "right" }), { desc = "Focus right" })
hl.bind(mainMod .. " + up",    hl.dsp.focus({ direction = "up" }),    { desc = "Focus up" })
hl.bind(mainMod .. " + down",  hl.dsp.focus({ direction = "down" }),  { desc = "Focus down" })
hl.bind(mainMod .. " + h",     hl.dsp.focus({ direction = "left" }),  { desc = "Focus left" })
hl.bind(mainMod .. " + l",     hl.dsp.focus({ direction = "right" }), { desc = "Focus right" })
hl.bind(mainMod .. " + k",     hl.dsp.focus({ direction = "up" }),    { desc = "Focus up" })
hl.bind(mainMod .. " + j",     hl.dsp.focus({ direction = "down" }),  { desc = "Focus down" })

hl.bind(mainMod .. " + SHIFT + left",  hl.dsp.layout("place left"),   { desc = "Place window left" })
hl.bind(mainMod .. " + SHIFT + right", hl.dsp.layout("place right"),  { desc = "Place window right" })
hl.bind(mainMod .. " + SHIFT + up",    hl.dsp.layout("place top"),    { desc = "Place window top" })
hl.bind(mainMod .. " + SHIFT + down",  hl.dsp.layout("place bottom"), { desc = "Place window bottom" })
hl.bind(mainMod .. " + SHIFT + h",     hl.dsp.layout("place left"),   { desc = "Place window left" })
hl.bind(mainMod .. " + SHIFT + l",     hl.dsp.layout("place right"),  { desc = "Place window right" })
hl.bind(mainMod .. " + SHIFT + k",     hl.dsp.layout("place top"),    { desc = "Place window top" })
hl.bind(mainMod .. " + SHIFT + j",     hl.dsp.layout("place bottom"), { desc = "Place window bottom" })

hl.bind("SHIFT + CTRL + up",   hl.dsp.layout("place top"),    { desc = "Place window top" })
hl.bind("SHIFT + CTRL + down", hl.dsp.layout("place bottom"), { desc = "Place window bottom" })

hl.bind("ALT + Tab", function()
    hl.dispatch(hl.dsp.window.cycle_next())
    hl.dispatch(hl.dsp.window.bring_to_top())
end, { desc = "Cycle next window" })
hl.bind("ALT + SHIFT + Tab", function()
    hl.dispatch(hl.dsp.window.cycle_next({ next = false }))
    hl.dispatch(hl.dsp.window.bring_to_top())
end, { desc = "Cycle previous window" })

local function resize_active(dir, step)
    local dx = (dir == "right" and step) or (dir == "left" and -step) or 0
    local dy = (dir == "down" and step) or (dir == "up" and -step) or 0
    return function()
        local active = hl.get_active_window()
        if not active then return end
        if active.floating then
            hl.dispatch(hl.dsp.window.resize({ x = dx, y = dy, relative = true }))
        else
            hl.dispatch(hl.dsp.layout("resize " .. dir .. " " .. step))
        end
    end
end

hl.bind(mainMod .. " + CTRL + left",  resize_active("left", 30),  { repeating = true, desc = "Resize window left" })
hl.bind(mainMod .. " + CTRL + right", resize_active("right", 30), { repeating = true, desc = "Resize window right" })
hl.bind(mainMod .. " + CTRL + up",    resize_active("up", 30),    { repeating = true, desc = "Resize window up" })
hl.bind(mainMod .. " + CTRL + down",  resize_active("down", 30),  { repeating = true, desc = "Resize window down" })
hl.bind(mainMod .. " + CTRL + h",     resize_active("left", 30),  { repeating = true, desc = "Resize window left" })
hl.bind(mainMod .. " + CTRL + l",     resize_active("right", 30), { repeating = true, desc = "Resize window right" })
hl.bind(mainMod .. " + CTRL + k",     resize_active("up", 30),    { repeating = true, desc = "Resize window up" })
hl.bind(mainMod .. " + CTRL + j",     resize_active("down", 30),  { repeating = true, desc = "Resize window down" })

for i = 1, 9 do
    hl.bind(mainMod .. " + " .. i,         hl.dsp.focus({ workspace = i }),       { desc = "Switch to workspace " .. i })
    hl.bind(mainMod .. " + SHIFT + " .. i, hl.dsp.window.move({ workspace = i }), { desc = "Move window to workspace " .. i })
end

hl.bind(mainMod .. " + mouse:272", hl.dsp.window.drag(),   { mouse = true, desc = "Move window (drag)" })
hl.bind(mainMod .. " + mouse:273", hl.dsp.window.resize(), { mouse = true, desc = "Resize window (drag)" })

hl.bind("XF86AudioRaiseVolume",  hl.dsp.exec_cmd("wpctl set-volume -l 1 @DEFAULT_AUDIO_SINK@ 5%+"),  { locked = true, repeating = true, desc = "Volume up" })
hl.bind("XF86AudioLowerVolume",  hl.dsp.exec_cmd("wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-"),       { locked = true, repeating = true, desc = "Volume down" })
hl.bind("XF86AudioMute",         hl.dsp.exec_cmd("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle"),      { locked = true, repeating = true, desc = "Toggle mute" })
hl.bind("XF86AudioMicMute",      hl.dsp.exec_cmd("wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle"),    { locked = true, repeating = true, desc = "Toggle mic mute" })
hl.bind("XF86MonBrightnessUp",   hl.dsp.exec_cmd("brightnessctl set 5%+"),                   { locked = true, repeating = true, desc = "Brightness up" })
hl.bind("XF86MonBrightnessDown", hl.dsp.exec_cmd("brightnessctl -n200 set 5%-"),                   { locked = true, repeating = true, desc = "Brightness down" })
hl.bind("XF86TouchpadToggle",    function() _G.touchpad_toggle_manual() end,                       { desc = "Toggle touchpad" })
hl.bind(mainMod .. " + ALT + T", function() _G.touchpad_toggle_manual() end,                       { desc = "Toggle touchpad" })

hl.define_submap("input_lock", function()
    hl.bind(mainMod .. " + code:49 + Escape", function() set_input_lock(false) end, { locked = true, desc = "Unlock keyboard & touchpad (Win + Yo + Esc)" })
    hl.bind(mainMod .. " + Escape", function()
        if hl.is_key_down("grave") or hl.is_key_down("Cyrillic_io") then
            set_input_lock(false)
        end
    end, { locked = true })
    hl.bind(mainMod .. " + code:49", function()
        if hl.is_key_down("Escape") then
            set_input_lock(false)
        end
    end, { locked = true })
    hl.bind("catchall", hl.dsp.no_op(), { ignore_mods = true })
end)

pcall(dofile, home .. "/.config/hypr/local.lua")
