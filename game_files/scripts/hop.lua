-- hop.lua: makes this node hop while the player is close by.

function on_start(self)
    self.home = self.node.position      -- where the node was placed in the editor
    self.t = 0
end

function on_update(self, dt)
    local near = game.player_position():distance(self.node:world_position()) < 4
    if near then
        self.t = self.t + dt
        local lift = math.abs(math.sin(self.t * 6)) * 0.4
        self.node.position = self.home + vec3(0, lift, 0)
    elseif self.t > 0 then
        self.t = 0
        self.node.position = self.home
    end
end
