#include "uinput.hpp"
#include <helpers/logger.hpp>

namespace wolf::core::input {

std::vector<inputtino::libevdev_event_ptr> fetch_events(const libevdev_ptr &dev, int max_events) {
  std::vector<inputtino::libevdev_event_ptr> events;
  auto flags = LIBEVDEV_READ_FLAG_NORMAL;
  for (int read_events = 0; read_events < max_events; ++read_events) {
    input_event evt{};
    const auto status = libevdev_next_event(dev.get(), flags, &evt);
    if (status < 0)
      break;

    // After SYN_DROPPED, read the device state delta in sync mode.
    flags = status == LIBEVDEV_READ_STATUS_SYNC ? LIBEVDEV_READ_FLAG_SYNC : LIBEVDEV_READ_FLAG_NORMAL;
    if (evt.type != EV_SYN)
      events.push_back(std::make_shared<input_event>(evt));
  }
  return events;
}

std::vector<inputtino::libevdev_event_ptr> fetch_events(int uinput_fd, int max_events) {
  std::vector<inputtino::libevdev_event_ptr> events = {};
  struct input_event ev {};
  int ret, read_events = 0;
  while (read_events < max_events && (ret = read(uinput_fd, &ev, sizeof(ev))) == sizeof(ev)) {
    events.push_back(std::make_shared<input_event>(ev));
    read_events++;
  }
  if (ret < 0 && errno != EAGAIN) {
    logs::log(logs::warning, "Failed reading uinput fd; ret={}", strerror(errno));
  } else if (ret > 0) {
    logs::log(logs::warning, "Uinput incorrect read size of {}", ret);
  }

  return events;
}

} // namespace wolf::core::input
