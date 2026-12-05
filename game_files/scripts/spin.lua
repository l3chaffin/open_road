-- spin.lua: turns this node around its local Z axis.
-- On the windmill's Sails node; the wind picks up at night.

speed = 30          -- degrees per second; edit and save while playing to see it change

function on_update(self, dt)
    local hour = game.hour()
    local wind = (hour > 19 or hour < 6) and 2 or 1
    local r = self.node.rotation
    r.z = (r.z + speed * wind * dt) % 360
    self.node.rotation = r
end
