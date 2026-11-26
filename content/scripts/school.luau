local function rotate(v, u, w)
    return v + 2 * vector.cross(u, vector.cross(u, v) + w * v)
end

local function population(self)
    local tank = self:related('aq.reservoir', 'out')[1]
    if self.state.tank ~= tank then
        if self.state.tank then self:contribute(self.state.tank, 'aq.consumption', 0) end
        self.state.oxygen, self.state.water = 0, 0
        if tank then self:emit(tank, 'aq.condition_request') end
    end
    self.state.tank = tank
    if tank then
        local alive = if not self.state.dead then 5 else 0
        self:contribute(tank, 'aq.consumption', alive * self:setting('aq.consumption_rate'))
    end
end

local function status(self)
    local oxygen = self.state.oxygen or 0
    local rate = self:setting('aq.recovery_rate')
    if oxygen < 0.0005 then rate = -self:setting('aq.severe_rate')
    elseif oxygen < 0.003 then rate = -self:setting('aq.stress_rate') end
    if self.state.dead then rate = 0 end
    -- Every fish shares the same water and starts healthy. Their actual public
    -- health processes follow that common environment without per-fish scripts.
    self:rate('aq.health', rate, 0, 1)
    for _, fish in self:parts() do self:rate('aq.health', rate, 0, 1, fish) end
end

local function exhausted(self)
    if not self.state.dead and (self:get('aq.health') or 0) <= 0 then
        self.state.dead = true
        self:rate('aq.health', 0, 0, 1)
        for _, fish in self:parts() do
            self:set('aq.alive', false, fish)
            self:rate('aq.health', 0, 0, 1, fish)
        end
        population(self)
    end
end

-- Part order is the authored model's sorted names: two rays, shark, sea lion, bass.
local actors = {
    {first=1,last=6,radius=7,height=4.4,speed=.105,phase=0},
    {first=7,last=12,radius=4.7,height=6.4,speed=.12,phase=2.1},
    {first=13,last=19,radius=8,height=2.8,speed=.15,phase=3.7},
    {first=20,last=26,radius=6,height=5.2,speed=.14,phase=5.2},
    {first=27,last=30,radius=6.8,height=2.1,speed=.075,phase=1.4},
}
local function swim(self)
    self:after(.1,'aq.swim')
    local origin=self:object().position
    local parts=self:parts()
    if not self.state.offsets_ready then
        for index,part in parts do
            local offset=self:object(part).position-origin
            self.state[index*3]=offset.X
            self.state[index*3+1]=offset.Y
            self.state[index*3+2]=offset.Z
        end
        self.state.offsets_ready=true
    end
    local rows={}
    local t=self:now()
    for species,actor in actors do
        local a=t*actor.speed+actor.phase
        local heading=a+math.pi/2
        local center=vector.create(actor.radius*math.cos(a),actor.radius*math.sin(a),
            if self.state.dead then .9 else actor.height+.35*math.sin(t*.22+actor.phase))
        local yaw={x=0,y=0,z=math.sin(heading/2),w=math.cos(heading/2)}
        for index=actor.first,actor.last do
            local local_index=index-actor.first+1
            local flap=0
            if species<=2 and (local_index==4 or local_index==5) then
                flap=.22*math.sin(t*1.65+actor.phase)*(if local_index==4 then 1 else -1)
            elseif species==4 and (local_index==4 or local_index==6) then
                flap=.24*math.sin(t*1.8)*(if local_index==4 then 1 else -1)
            end
            if self.state.dead then flap=0 end
            local half=flap/2
            local q={x=yaw.w*math.sin(half),y=yaw.z*math.sin(half),z=yaw.z*math.cos(half),w=yaw.w*math.cos(half)}
            if local_index==actor.last-actor.first+1 then
                local tail=if self.state.dead then 0 else .12*math.sin(t*2.3+actor.phase)
                q={x=0,y=0,z=math.sin((heading+tail)/2),w=math.cos((heading+tail)/2)}
            end
            local offset=vector.create(self.state[index*3],self.state[index*3+1],self.state[index*3+2])
            rows[#rows+1]={object=parts[index],position=origin+center+rotate(offset,vector.create(0,0,yaw.z),yaw.w),rotation=q}
        end
    end
    self:move_part(rows)
end

return {
    kind='model', contributes={'aq.consumption'},
    watches={'aq.reservoir',
        {term='aq.health',thresholds={{predicate='at_most',value=0}}}},
    on={
        ['base.start']=function(self)
            if self:get('aq.health') == nil then self:set('aq.health',1) end
            if self.state.dead == nil then self.state.dead = false end
            for _, fish in self:parts() do
                self:set('aq.health',self:get('aq.health'),fish)
                self:set('aq.alive',not self.state.dead,fish)
            end
            population(self)
            status(self)
            self:after(0.1,'aq.swim')
        end,
        ['aq.swim']=swim,['aq.health']=exhausted,
        ['aq.condition_update']=function(self, sender, condition)
            if sender ~= self:related('aq.reservoir', 'out')[1] then return end
            self.state.oxygen, self.state.water = condition.oxygen, condition.liquid
            status(self)
        end,
        ['aq.reservoir']=function(self) population(self) status(self) end,
    },
}
