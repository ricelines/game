#include "catalog/catalog.hpp"
#include "step.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace amber::step {
namespace {
PhysicsRoles physics_roles(const amber::catalog::State &catalog_state) {
  const auto &physics = catalog_state.mechanical.values.at("physics");
  return {physics.at("density").get<TermId>(), physics.at("transmission").get<TermId>(),
          physics.value("friction", TermId{}), physics.value("restitution", TermId{})};
}
void refresh_body(space::Space &space, const GeometryAssets &geometry,
                  const amber::catalog::State &catalog_state, const react::ValueRead &values,
                  PhysicsRoles roles, PhysicsDefaults defaults, Handle h,
                  const amber::step::Clock &clock) {
  const auto identity = values.identity;
  const auto slot = h.slot();
  const auto asset = catalog::resolve_asset(catalog_state.models, catalog_state.parameters,
                                            identity.model[slot], values.params[slot]);
  const auto definition = describe_physics(
      geometry, catalog_state.assets.rows.at(asset.hash), values,
      {identity.model[slot], values.params[slot], identity.material[slot], values.plots[slot], h},
      identity.flags[slot], roles, defaults, clock);
  const auto &spec = definition.body;
  if (!spec.geometry)
    return;
  if (!(spec.mass_kg > 0) || !std::isfinite(spec.mass_kg) ||
      !std::isfinite(spec.surface.friction) || spec.surface.friction < 0 ||
      !std::isfinite(spec.surface.restitution) || spec.surface.restitution < 0 ||
      !std::isfinite(spec.surface.transmission) || spec.surface.transmission < 0 ||
      spec.surface.transmission > 1)
    throw std::invalid_argument("material edit produces invalid native mass or surface");
  if (space::body_motion(space, identity, h)) {
    const auto result = space::set_properties(space, identity, h, {spec.mass_kg, spec.surface});
    if (result.status != space::Status::Ok)
      throw std::invalid_argument(space::status_text(result.status));
  }
}
} // namespace
void refresh_material(space::Space &space, const GeometryAssets &geometry,
                      const amber::catalog::State &catalog_state, const react::ValueRead &values,
                      PhysicsRoles roles, PhysicsDefaults defaults,
                      std::span<const TermId> materials, const amber::step::Clock &clock) {
  const auto identity = values.identity;
  for (std::uint32_t slot = 1; slot < identity.model.size(); ++slot)
    if (identity.model[slot] &&
        std::ranges::find(materials, identity.material[slot]) != materials.end())
      refresh_body(space, geometry, catalog_state, values, roles, defaults, identity.at(slot),
                   clock);
}
void refresh_masses(space::Space &space, const GeometryAssets &geometry,
                    const amber::catalog::State &catalog_state, const react::ValueRead &values,
                    PhysicsDefaults defaults, std::span<const FactKey> changed,
                    const amber::step::Clock &clock) {
  const auto roles = physics_roles(catalog_state);
  for (const auto fact : changed)
    if (fact.term == values.mass_term && values.identity.valid(fact.subject) &&
        values.identity.model[fact.subject.slot()])
      refresh_body(space, geometry, catalog_state, values, roles, defaults, fact.subject, clock);
}
} // namespace amber::step
