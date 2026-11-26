#include "step.hpp"

#include <tracy/Tracy.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace amber::step {
PhaseCosts::PhaseCosts(std::size_t window) : samples_(window) {
  if (!window)
    throw std::invalid_argument("phase average window must be positive");
}
void PhaseCosts::observe(double milliseconds) {
  total_ -= samples_[next_];
  samples_[next_] = milliseconds;
  total_ += milliseconds;
  next_ = (next_ + 1) % samples_.size();
  count_ = std::min(count_ + 1, samples_.size());
}
double PhaseCosts::mean_ms() const {
  return count_ ? total_ / static_cast<double>(count_) : 0;
}
Frame begin_frame(Clock &clock, const Settings &settings, const PhaseCosts &costs,
                  step::WorkQueues &queues, step::TimerWheel &timers,
                  std::vector<step::Work> arrived, Monotonic::time_point now) {
  ZoneScopedN("due work and inputs");
  if (settings.step_hz <= 0 || !std::isfinite(settings.step_hz) || settings.margin_ms < 0 ||
      !std::isfinite(settings.margin_ms) || !settings.average_steps)
    throw std::invalid_argument("invalid scheduler settings");
  if (clock.next_start == Monotonic::time_point{})
    clock.next_start = now;
  const double period_ms = 1000.0 / settings.step_hz;
  const auto duration = [](double milliseconds) {
    return std::chrono::duration_cast<Monotonic::duration>(
        std::chrono::duration<double, std::milli>(milliseconds));
  };
  Frame frame{++clock.step,
              now,
              now + duration(std::max(0.0, period_ms - costs.mean_ms() - settings.margin_ms)),
              clock.next_start + duration(period_ms),
              0,
              0};
  step::promote_due(timers, clock.step, queues);
  step::append_inputs(queues, std::move(arrived));
  return frame;
}
bool admits(const Frame &frame, Monotonic::time_point now) {
  return now < frame.handler_deadline;
}
Monotonic::time_point finish_frame(Clock &clock, PhaseCosts &costs, const Frame &frame,
                                   double other_phase_ms, Monotonic::time_point now) {
  costs.observe(other_phase_ms);
  if (now > frame.boundary) {
    ++clock.overruns;
    clock.next_start = now;
  } else
    clock.next_start = frame.boundary;
  return clock.next_start;
}
std::optional<std::variant<ForegroundItem, react::BackgroundItem, elaborate::FixtureResult,
                           step::authoring::Completion>>
next_work(WorkQueues &queues, Frame &frame, std::deque<elaborate::FixtureResult> &fixtures,
          std::deque<step::authoring::Completion> &authored, Monotonic::time_point now) {
  if (!frame.foreground || admits(frame, now)) {
    if (auto item = pop_foreground(queues)) {
      ++frame.foreground;
      return std::move(*item);
    }
    if (!fixtures.empty()) {
      auto item = std::move(fixtures.front());
      fixtures.pop_front();
      ++frame.foreground;
      return item;
    }
    if (!authored.empty()) {
      auto item = std::move(authored.front());
      authored.pop_front();
      ++frame.foreground;
      return item;
    }
  }
  if (!frame.background || admits(frame, now)) {
    if (auto item = pop_background(queues)) {
      ++frame.background;
      return std::move(*item);
    }
  }
  return {};
}
nlohmann::json state_report(const ObjectState &objects, const catalog::State &catalog,
                            const react::State &react_state, const amber::step::Clock &clock,
                            std::size_t script_errors, const TimerWheel &pending_timers) {
  const auto values = react::value_read(objects, catalog, react_state);
  const auto poses = transforms(objects.objects);
  const auto now = clock.step;
  const auto hz = clock.hz;

  using Json = nlohmann::json;
  Json rows = Json::array();
  for (std::uint32_t slot = 1; slot < values.identity.model.size(); ++slot) {
    const auto h = values.identity.at(slot);
    if (!values.identity.valid(h))
      continue;
    Json quantities = Json::object();
    for (const auto term : react_state.inspection_terms) {
      const auto answer = react::read(values, h, term, now, hz);
      if (answer.present && answer.value.is_numeric())
        quantities[values.terms.rows[term].name] = answer.value.numeric();
    }
    // Model ids can be renumbered by a migration; asset and material say what the object is.
    const auto model = values.identity.model[slot];
    rows.push_back(
        {{"handle", to_string(h)},
         {"model", model},
         {"asset", catalog::resolve_asset(catalog.models, catalog.parameters, model,
                                          objects.objects.params[slot])
                       .hash},
         {"material", values.terms.rows[values.identity.material[slot]].name},
         {"position", {poses.position[slot].x, poses.position[slot].y, poses.position[slot].z}},
         {"values", std::move(quantities)}});
  }
  Json world_scripts = Json::array();
  for (const auto &world : react_state.world_scripts) {
    Json state = Json::object();
    std::size_t bytes = 0;
    if (const auto found = react_state.states.find({{}, world.script});
        found != react_state.states.end()) {
      bytes = found->second.bytes;
      for (const auto &[key, atom] : found->second.values) {
        const auto name = std::holds_alternative<std::string>(key)
                              ? std::get<std::string>(key)
                              : std::to_string(std::get<std::int64_t>(key));
        std::visit(
            [&](const auto &value) {
              if constexpr (std::is_same_v<std::decay_t<decltype(value)>, Handle>)
                state[name] = to_string(value);
              else
                state[name] = value;
            },
            atom);
      }
    }
    world_scripts.push_back({{"space", world.space},
                             {"script", world.script},
                             {"writing", world.writing},
                             {"state", std::move(state)},
                             {"state_bytes", bytes}});
  }
  std::size_t allocation_count = 0;
  for (const auto &[subject, shares] : react_state.allocations.values) {
    (void)subject;
    allocation_count += shares.size();
  }
  return Json{{"step", now},
              {"objects", std::move(rows)},
              {"world_scripts", std::move(world_scripts)},
              {"script_errors", script_errors},
              {"timers", step::timers(pending_timers).size()},
              {"allocations", allocation_count}};
}
void record_frame(record::Journal &journal, record::Writer &writer, net::RecordFeed &feed,
                  IdentityRead ids, TransformRead poses, std::size_t &script_errors) {
  auto records = journal.take();
  for (const auto &event : records)
    if (event.value("status", std::string{}) == "error" ||
        event.value("status", std::string{}) == "cutoff")
      ++script_errors;
  net::append_records(feed, records, ids, poses);
  writer.submit(std::move(records));
}
} // namespace amber::step
