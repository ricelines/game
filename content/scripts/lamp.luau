local function update(self)
    local on = self:get('base.on')
    local intensity = if on then self:setting('base.rated_power') * self:setting('base.candela_per_watt') else 0
    self:set('base.intensity', intensity)
    for _, part in self:parts() do
        self:set('base.intensity', if intensity > 0 then 1 else 0, part)
    end
end

return {
    kind = 'model',
    watches = {'base.on', 'base.rated_power', 'base.candela_per_watt'},
    actions = {['base.switch'] = {right = 'use', reach = true}},
    on = {
        ['base.start'] = function(self)
            if self:get('base.on') == nil then self:set('base.on', true) end
            update(self)
        end,
        ['base.on'] = update, ['base.rated_power'] = update, ['base.candela_per_watt'] = update,
        ['base.switch'] = function(self, _, args)
            self:set('base.on', if args.on == nil then not self:get('base.on') else args.on)
            update(self)
        end,
    },
}
