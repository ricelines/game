# Authoring models and scripts

Scripts are Luau files returning declarations and handlers. Models are build123d programs submitted to the bake service. Authoring files needs no body in the world. Placing, using and changing objects happens through ordinary actions and their permissions.

## A script

```lua
return {
    kind = 'model',
    watches = {'example.enabled'},
    contributes = {'example.supply'},
    actions = {['example.toggle'] = {right='use', reach=true}},
    on = {
        ['example.toggle'] = function(self, sender, args)
            self:set('example.enabled', not self:get('example.enabled'))
        end,
        ['example.enabled'] = function(self)
            local recipient = self:related('example.connected_to', 'out')[1]
            if recipient then
                self:contribute(recipient, 'example.supply', self:get('example.enabled') and 4 or 0)
            end
        end,
    },
}
```

These example terms must exist in the registry. A declaration's `kind` is `model`, `instance`, `rule` or `world`. Object `actions` map action names to their required right: `use`, `take`, `move`, `edit`, `copy`, `transfer` or `destroy`; optional `reach=true` checks the selected target's reach. World scripts declare targetless actions with empty entries, for example `actions={['example.quote']={}}`. `on` maps registered trigger names to functions.

Handlers receive `(self, sender, args, caller)`. For an action, `caller` is `'p:N'` for a player or a readonly `{script = 's:N', on = handle}` table for a script; `on` is nil for a world script. Events and timers receive nil. This identifies the caller and grants no authority; a handler still uses only its own grants. A selected object's action receives the acting body or script object as sender. A body's action receives its selected target as sender. Events carry their actual sender. `self.handle` is the installed object, or nil for a world script; `self.script` is the current script ID. Both are readonly. Handles preserve their generation and compare by identity. Keep them as handles rather than converting them into numbers.

A world script is attached to the world itself. It has persistent `self.state`, settings, timers and ordinary checked actions, with explicit grants for land, accounts and objects. It has no object quantities, parts, pose or object ownership rights. Its actions are available without an object target or a distance restriction. World scripts cannot declare `watches`; to react to a world setting change, put a handler under that setting's name in `on` and read its current value with `self:setting`. `self:act('engine.edit_text', nil, {text={writing='...'}})` publishes its writing in its world space; browsing that space exposes the writing and action signatures.

A watch is a name or `{term='example.level', thresholds={{predicate='below',value=2}}}`. Predicates are `above`, `at_least`, `below`, `at_most`. Shared quantities may follow the relation declared by their term. Thresholds schedule boundary crossings rather than polling every step.

The validation worker compiles the file, runs its top level once under a 50 ms limit, and derives the declaration. Literal `set` and `rate` calls declare their state terms automatically; dynamic terms need a `sets` list. Contributions need a `contributes` list. Unknown terms, wrong sources/kinds and unknown rights are rejected. `slots` describes requested installation permissions; declaring a slot does not grant it.

A rule also needs `applies_to={material='example.material'}` or `{flag='example.flag'}` and nonempty fixture tests. Tests use `given`, `when`, `expect`, because `then` is a Luau keyword. Elaborator approval and activation control where a rule runs. They give it no extra mutation, construction or financial authority.

## Values and reactions

| Call | Result or effect |
|---|---|
| `self:get(term, h?)` | Quantity/flag of self, or of any object as inspect shows it, from its intrinsic, measured, state, setting or combined source; nil when absent. |
| `self:setting(term)` | Own setting with instance → model → plot → world fallback, or the world setting for a world script. Zero and false are real overrides. |
| `self:set(term, value, part?)` | Write declared, non-shared state on self or an actual declared part. Setting a quantity stops its old rate. |
| `self:rate(term, per_second, lo, hi, part?)` | Fold current state, then set its steady rate and bounds. |
| `self:related(relation, 'out' or 'in')` | Current handles at the relation's other end. |
| `self:contribute(subject, term, amount)` | Replace self's contribution to a declared combined term on self or a related subject. Zero can withdraw an old contribution after disconnection. |
| `self:get_share(subject, demand_term)` | Compute self's allocation from current contributions/settings. Earlier writes in this handler are visible. |
| `self:emit(target, event, payload?)` | Queue an event to self, a declared part, a related endpoint or a handle from the current event. Finding an unrelated object with a query does not permit emitting to it. |
| `self:after(seconds, event, payload?)` | Send an event to self later. Zero means the next step. |
| `self:act(action, target?, args?, {accept={term=amount}}?)` | Perform an ordinary checked action synchronously and return its real result. Use nil for targetless actions. `accept` lets the action's handlers transfer up to that much of each conserved term into this object. |
| `self:parts()` | Actual declared part handles. |
| `self:now()` / `self:random()` | World seconds / pseudo-random number. |

Values use SI units. Term kinds are `quantity`, `flag`, `event`, `relation`, `action`, `material`; scalar sources are `intrinsic`, `measured`, `state`, `setting`. Shared combiners are `sum`, `max`, `any`, `share_equal`, `share_priority`. A demand term names its paired supply and optional priority setting. Contributions belong to their contributors: withdraw on disconnection; destroying a contributor removes its contributions.

`self.state` persists a flat mapping of integer/string keys to numbers, booleans, strings and handles. Nil deletes an entry. Tables/functions cannot be stored there. Generic iteration and `#self.state` work; use ordinary local tables for scratch work. State changes are immediate and survive errors/cutoffs. Reading a handle from state does not acquire it for the current run.

Events accept a scalar, handle, string, vector or flat record of at most 64 named fields. Actions use their registered inputs, including structured native records. Luau vectors and handles are converted at that boundary; returned `created` entries are actual typed handles. Reading another object's value changes nothing; related objects change each other through authored events, contributions or ordinary actions. Knowing a printed name grants nothing.

`base.mass` is conserved. Until matter moves in or out, an object's mass is measured: its asset's volume times its material's density. `engine.transfer` moves mass between objects, as when a sheep eats grass. Only approved rule and world scripts `set` or `rate` it, for exchanges with what the world does not model, such as growth from air or breath. A dynamic body's physics follows its mass. `self:measure_model` and `self:measure_instance` report `own_mass_kg`, the object without its declared parts.

A handler may receive conserved amounts the sender accepted: the action carries `accept={term=amount}`, and the handler's `engine.transfer` to the sender needs no grant on it up to that amount. A sheep grazes with `self:act('base.graze', plant, {amount=0.001}, {accept={['base.mass']=0.001}})`; the plant rule moves the bite and regrows the plant from light and root water. Materials report their composition as mass fractions (`base.moisture`, `base.carbohydrate`, `base.fibre`, `base.lignin`, `base.protein`, `base.fat`); an eater's script decides how much of each it digests.

## Ordinary actions and authority

`self:act` always acts as this script at its own installation, on an object or the world. It never borrows the player who triggered a handler. It needs its own grants for other objects, land, accounts and avatars. Direct object state writes stay limited to self and declared parts. Timers have the same authority as other script runs.

```lua
local result = self:act('engine.create', nil, {
    model='m:42', position=vector.create(3, 1, 0),
})
if result.ok then
    self.state.created = result.created[1]
    self.state.tokens = (self.state.tokens or 0) - 1
end
```

The action has finished before the next Lua statement. There is no queued construction request or transaction around the handler. Check `result.ok` before any bookkeeping. A later error does not undo a completed action or earlier writes. If an action retires this script's state, its suspended handler ends instead of continuing through a deleted row.

Results include `effect='applied'`, `effect='started'`, or `effect='none'` with `no_effect`, `no_handler` or `not_modeled`. Denials contain `need`, `on`, `why`, `fix`. Bad inputs carry a signature and specific problem. An undeclared action is still tried through ordinary Use/reach checks and world-rule dispatch. A world rule may declare the actions it answers, with right `use` and reach; they are listed with the object's own actions.

The start file's models are a public library anyone may place. A model registered later is private: only its author and its group's members may place or edit it. `inspect('models')` lists the models you may place.

The starting native operations include:

| Action | Inputs and purpose |
|---|---|
| `engine.create` | `{model, params?, material?, position, rotation?}`; destination Build and the right to place the model. Returns actual `created` handles. |
| `engine.reconfigure` | Target plus `{model, params?, material?}`; Edit and reach. |
| `engine.destroy` | Target, `{}`; Destroy, including authorized hidden inventory. |
| `engine.remove_models` | `{"models":["m:123"]}` removes your unused definitions, their variants and their unshared parts. Placed and stored objects keep their models in use. |
| `engine.grasp` | Item plus `{local_pose?}`; Take and reach. |
| `engine.attach` | Moving object plus `{parent, local_pose?}`; Move on subject, Use/reach on parent. |
| `engine.release` | Attached object plus `{linear?, angular?}`; relinquish a current held item or use its motion authority. |
| `engine.impulse` | Object plus `{momentum, point}`; real physics under Move/reach. Foreign avatar animation needs its separate Avatar grant. |
| `engine.transfer` | Source plus `{to, term, amount, to_max?}`; conserved quantity, source Move and recipient Use, or the recipient's `accept` when a handler answers its action. Availability and bounds cap the transfer; returns actual `amount`. |
| `engine.world_setting` | `{values={term=value, ...}}`; architects change world defaults. Object, model and plot overrides retain precedence; null removes a default. Scripts cannot use a player's architect role. |
| `engine.solar_clock` | Architect only. Set any combination of `hour` (`0 <= hour < 24`, so 18.5 means 18:30), `paused` (true to hold, false to resume), and `day_seconds` (at least 1 simulation second per full solar day). Omitted fields keep their values. With no inputs, read the current clock. |

Land actions are `engine.offer_plot {plot, price, buyer?, expires_s?}`, `engine.set_offer_price {offer, price}`, `engine.accept {offer, max_price, payer?, beneficiary?}`, `engine.return` on an item, `engine.abandon_plot {plot}`, `engine.split_plot {plot, x}` or `{plot, y}`, and `engine.join_plots {plots={a,b}}`. Buying land can be remote. Acceptance never pays more than `max_price`. Return requires the plot's Return right; a live Build grant protects the item's owner until revoked. Returned goods bypass the mailbox gift cap.

An architect can transfer a lot to the system with `engine.dedicate_plot {plot}`. Buildings and contents stay in place, public entry is enabled, and the architects group can maintain it. Dedication closes an existing offer and clears land grants issued by the former owner. System ownership is tax-exempt. A lot is for sale only while it has an active offer. An architect or a script with Transfer can list a system lot with `engine.offer_plot {plot, price}`. The automatic auction lists lots from its inventory. Surveying adds new sale lots to inventory, and abandonment returns eligible lots to it. Dedication and purchase remove a lot. Inspection reports inventory membership as `auction_pool` and an active listing as `for_sale`.

Each piece of a split needs a usable edge on a public way. An architect can use `engine.survey {plots=[{kind="alley", bounds=[0,168,8,200]}, {kind="lot", bounds=[8,168,208,200]}]}` to add previously unsurveyed land. An installed script can call the same action when it holds an unexpired root grant with scope `{"all_land": true}` and right `land_survey`. The right permits surveying only. Bounds are whole metres in `[min x, min y, max x, max y]` order. Ways must connect to the public network and lots must touch a public way. The new lots go into the ordinary land pool.

The world land script accepts `base.land_pay {plot?, amount}` without a target, from anywhere, during a lot's notice window and up to its payment deadline. Each payment covers a full period of `base.land_period_days` (30 by default), charged at the current daily tax and rounded up to whole money, and advances the existing deadline by that period. Ask `base.land_quote` targeting `plot:N` for the current bill and deadline, then give that exact amount. A plot, offer, trade or grant handle given as an action's target fills that action's input of the same name. Without `plot`, pay the sum of the individual full bills for your taxable lots currently in their notice windows. The payment needs your capped Spend grant to the world land script. `base.land_auto {on}` requests automatic full payment at each deadline. The courtesy notice arrives `base.land_notice_days` before the deadline and contains no bill amount; the bill is calculated when paid. Inspect `land` for the plots within sight, nearest first; add `for_sale=true` to search lots on offer anywhere (`sort` by `price`, `distance` or `area`), or `owner` (`self` or `p:N`) to list a player's lots. `fronts`, `max_price` and `min_area` narrow any listing, and `next_cursor` continues it. Each row gives the plot's `center` to walk to, its `inspect` target and, when you can buy it, the exact `accept` call. The listing also carries the land script's rules: current rates, exemption, open discount, period and announced setting changes. Inspect `plot:N` for a particular plot; action listings for either space include land actions. An unpaid lot returns to the pool at its deadline, with no grace; everything on it is returned to its owners.

Newcomers arrive at Port Zero, the covered monorail platform at the origin. Public sandbox lots begin at (8, 82) and (24, 82), north of Port Zero, in both start modes. Root keeps them, and everyone may build, enter and run scripts there; the land market never offers them. The world sweeper holds root's Return grant and returns things to their current owners after they have been observed there for `base.sandbox_hours` (24 hours by default), checking every `base.sandbox_sweep_seconds` (600 seconds). Automatic returns leave system-owned objects and objects assigned to the architects group in place, including assemblies containing a protected part. Public architect builds keep their individual owner and give the architects group full group rights. Build in a sandbox and sell what you make to earn money. Joining gives no land. Each newcomer receives `base.join_money` credits from root and becomes an architect while `base.join_architect` is true; architects change both with `engine.world_setting`.

`engine.notify {player, text}` sends a notice only from a script to a player who has given that installed script a live grant. Text is cut at 280 code points. Notices wait for login when the player is away.

Scripts holding Transfer or Return on affected land receive `base.plot_changed` with `{op, plot, other, owner, old_owner, area, other_area}`. Owners are `p:N` strings. Every event also captures the resulting lot's `min` and `max` vectors (x/y bounds, z=0), `fronts`, `port`, `port_x`, `open` and `build_open`. The event includes the resulting plot’s `auction_pool` membership. For `split`, `other` is the new lot, areas describe the resulting pieces, and `other_min`, `other_max`, `other_fronts`, `other_port`, `other_port_x`, `other_open` and `other_build_open` describe the new piece. For `join`, `other` is the removed lot and areas describe the original pieces: `other_*` captures that removed lot before joining, while `old_min`, `old_max`, `old_fronts`, `old_port`, `old_port_x`, `old_open` and `old_build_open` capture the survivor before joining. These facts remain as they were at the change even if another action has since changed or removed the lot; use them to process the change without reading the plots again. For `owner` or a public-entry permission change (`permissions`), `other` and `other_area` are zero and neither prefixed set is present. Newly surveyed pool lots send `owner` with both owners `p:0`.

The supplied instance lease requests `build`, `enter`, `run_scripts` and `return` on its object's plot. The plot owner sets `base.lease_terms {tenant, rent, grace_days}`. The tenant gives that installed lease a capped `spend` grant on their wallet, then calls `base.lease_sign {}`. The lease delegates land rights, charges the tenant, and revokes those rights and returns their things after unpaid grace. The owner remains responsible for land tax.

Native action poses use `{position={x,y,z}, rotation={x,y,z,w}}`, with both inner values arrays. Luau vectors also work for positions/velocities. `local_pose` is relative to its parent. Other action families cover scoped grants/revocation, money, ownership/trade, installation and elaboration. Their signatures appear in ordinary action listings; a known action needs no extra schema-discovery step.

## Physical primitives and exact reads

Body actions are authored Lua like other behavior. These primitives operate on ordinary physical objects:

| Call | Behavior |
|---|---|
| `self:navigate(point_or_handle, {speed_m_s=...}?)` | Start own movement, bounded by its mechanical profile. Returns `effect='started'` and intent ID. |
| `self:cancel_motion()` | Cancel own movement. |
| `self:sweep(self_or_part, translation)` | Collision-checked translation; returns actual position, status and obstruction. |
| `self:move_part(part, position, rotation?)` | Own independent part's world pose. Rotation uses `{x=...,y=...,z=...,w=...}`. |
| `self:move_part(rows)` | Batch `{object=part,position=vector,rotation?...}` rows. This enables no foreign motion. |
| `self:sound(payload, radius, local_site?, {kind='speech'}?)` | Spatial sound from self. Explicit speech supplies public speaker metadata; sound alone is not a stored-world change. |
| `world.near(self, radius)` | Exact nearby handles in `objects`. |
| `world.raycast(from, to)` | Exact first hit with object, position and fraction when present. |
| `world.lux(self, h?)` | Illuminance in lux at self or another thing, measured now as a look measures it. Watching `base.illuminance` instead keeps every selected thing sampled. |

The VM interrupt limits handler execution. Path and perception queries retain their configured count limits; native queries do not create a separate wall-clock budget.

While an object is in inventory or a mailbox its scripts do not run. On placement they receive `base.start` again with their existing ordinary script data; scripts decide what to restart. Old timer executions are not retained.

Readonly helpers are `self:object(handle?)` (model/material/params/owner/parent, position, quaternion array, installed scripts), `self:asset(handle?)` (immutable authored metadata and bake references, excluding geometry measurements), `self:material(material, term)`, `self:measure_model(model, params?, material?)`, `self:measure_instance(handle?)`. Measurements include disjoint material masses and `volume_m3`, the summed solid volume of the root and declared parts, distinct from container capacity; model measurements also expose local support faces as `supports`; instance measurements include declared parts, expose measured `capacity_m3`, and require a live handle acquired in the current run. `self:plot(plot_id?)` (plot, kind, owner, flat bounds, area, frontage, nearest port, public-entry `open` and public-build `build_open` flags and transfer/return grant holders), `self:plots(owner?)` (all plot IDs, one owner's plots, or the auction inventory with `self:plots('auction_pool')`), `self:plot_objects(plot_id)` supply settlement facts. These reads grant no rights. Poses are available as `self:object(handle).position` and `.rotation`.

## Assets, definition edits and limits

CAD programs export `build(params)` and optional `PARAMS`, `MATERIAL`, `SCRIPT`, `SITES`, `PARTS`, `REPLICATED`, `BINDINGS`. Geometry uses Z-up meters and base Z=0. A default asset has `params=0`; nonzero parameter-block IDs belong to that model family, and are not model IDs. For render shading, a CAD program can define `shading_groups(solid_index, faces)`. Return groups of faces that should share a lighting normal at their common vertices. Separate groups preserve even shallow folds. Omitted faces keep their CAD normals. The choice applies to all three render meshes and leaves the measured shape intact. Named moving parts are ordinary objects with their own handles. Collision and visible meshes come from real baked geometry.

For repeated parts, define the shape around the same local origin for every copy. Place the solid in the assembly and set its `PARTS[name]["origin"]` to that placement. For example, three identical panes can have distinct part names and positions and share one pane model. Each placed pane still has its own object handle. A common assembly origin bakes the spacing into the three meshes. Express sites on each part in its local coordinates, including the emitting site on a lamp face. Put that site on the surface or within 2 cm outside it. The server moves other sites to the nearest point on the emitting part’s full-detail mesh. Check the baked manifest: translated copies with identical declarations should reference the same child asset.

`BINDINGS.surface` selects a reusable appearance independently of geometry: `{albedo: "<PNG SHA-256>", tile_m: 2, strength: 1, tint: false}`. The image is published at `/assets/<hash>/albedo.png`; the starter package publishes `content/textures/*.png` there, and `amb submit image picture.png` publishes one from play and returns its `image` hash (PNG, at most 8 MiB and 4096 pixels a side). It is projected in local metres on every face, so CAD meshes need no texture coordinates. `tint: true` modulates the material color instead of replacing it; `strength` blends the finish with the material color. `relief_m` adds shallow surface relief from the image; `roughness` overrides the finish roughness. `stochastic: true` blends rotated texture patches for natural finishes; leave it off for directional grain or manufactured patterns. `world: true` keeps the projection continuous across separately rotated pieces. `metallic` overrides the finish metal response. For water, a positive `ripple_m` gives the amplitude in metres of crossing, client-animated surface waves (for example, 0.027 for a reflecting pool). Parts may declare their own surface binding. Updating the reference loads the new image live and keeps shared geometry shared.

The world's ground wears the surface of the model named by the world setting `base.ground_model` (a model number; 0 leaves the ground bare). Over terrain the surface may also name a tangent-space `normal` image and a second `patches` image that shows through in scattered patches; the starter Lawn does this with grass and sand. Revising that model with `base.revise_model` or pointing the setting at another model changes the ground for every viewer without a reload. The ground is the world's: it has no collision of its own beyond the flat terrain, and a plot's owner changes the look of their land by laying objects such as Lawn on it.

`BINDINGS` declares intent: motion, door travel, light and zone settings, character movement limits, and the observer's eye. It cannot supply the model's physical quantities. A character's height is its measured z extent; its radius is half the larger measured x or y extent. Its mass is solid volume times material density. `{"container": {}}` uses the measured liquid cavity's bounding box for containment. The bake rejects a container binding when the geometry has no liquid cavity. Capacity and cavity bounds come from verified standard geometry or the same retained liquid cells in the capacity measurement.

A variant registers baked parameters without changing placed objects. Apply it through an ordinary reconfiguration action. A model author can submit a baked proposal and call `base.revise_model` with `{model,proposal}`; its instances switch while keeping ownership, poses, matching part handles and instance state. This is an author operation, without a stock exchange or player authority forwarded through a rule.

A handler has a 5 ms protection deadline and a 4 MiB script memory limit. Nested actions keep the caller's running deadline. Earlier changes survive an error/cutoff, which is recorded. Only exchanges of valuables are all or nothing. Globals and captured tables are readonly; captured scalar mutation is rejected. There are no files, network, dynamic source loading or outside clocks. Scripts cannot create/resume coroutines; ordinary `act` suspension stays on the active handler call stack and is never saved in the world.

The physical primitives `engine.grasp`, `engine.release`, `engine.attach`,
`engine.impulse` and `engine.transfer` are called only by body scripts. Players
use their body's authored verbs, such as `base.hold`, `base.push` and `base.pour`.
Other native actions, including `engine.give`, `engine.offer` and `engine.grant`,
remain available to players. Physical primitives still check the script's own
grants; they do not inherit the triggering player's authority.

`BINDINGS.horizon = {repeat: [72, 0, 0]}` continues static scenery visually along a local-space vector to the camera horizon. The copies are background scenery, not objects: they add no collision, ownership, actions, or measured area. Author physical instances wherever interaction is required. Parts declare this binding separately.
