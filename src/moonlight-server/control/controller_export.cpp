#include "controller_export.hpp"

#ifdef __linux__
#include <array>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <regex>
#include <sstream>
#include <state/sessions.hpp>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace wolf::core::controller_export {
namespace {
struct Fd {
  int value = -1;
  explicit Fd(int value) : value(value) {}
  Fd(Fd &&other) noexcept : value(std::exchange(other.value, -1)) {}
  Fd &operator=(Fd &&other) noexcept {
    std::swap(value, other.value);
    return *this;
  }
  ~Fd() {
    if (value >= 0)
      close(value);
  }
};

struct Binding {
  std::string lobby, container, started;
  int pid = 0;
  bool operator==(const Binding &) const = default;
};

struct Watch {
  Fd socket;
  Binding binding;
  std::size_t stream;
  std::weak_ptr<events::JoypadTypes> pad;
};

constexpr int pool_size = 48;

void check_node(int fd, const std::filesystem::path &node, const std::string &syspath) {
  struct stat opened {
  }, current{};
  if (fstat(fd, &opened) || lstat(node.c_str(), &current) || !S_ISCHR(opened.st_mode) || !S_ISCHR(current.st_mode) ||
      opened.st_ino != current.st_ino || opened.st_dev != current.st_dev || opened.st_rdev != current.st_rdev ||
      major(opened.st_rdev) != 13 ||
      std::filesystem::canonical("/sys/dev/char/13:" + std::to_string(minor(opened.st_rdev))) != "/sys" + syspath)
    throw std::runtime_error("controller is not the assigned evdev attachment");
  std::array<unsigned char, (KEY_MAX + 8) / 8> buttons{};
  if (ioctl(fd, EVIOCGBIT(EV_KEY, buttons.size()), buttons.data()) < 0 ||
      !(buttons[BTN_SOUTH / 8] & (1 << (BTN_SOUTH % 8))))
    throw std::runtime_error("assigned event node is not a gamepad");
}

void grant(int socket, const std::string &family, const std::string &node, const std::string &syspath) {
  std::vector<Fd> owned;
  owned.reserve(pool_size);
  std::array<int, pool_size> grants{};
  int n = 0;
  for (int access : {O_RDONLY, O_RDWR}) {
    for (int flags : {0, O_NONBLOCK}) {
      for (int i = 0; i < pool_size / 4; ++i) {
        owned.emplace_back(open(node.c_str(), access | flags | O_CLOEXEC | O_NOFOLLOW));
        if (owned.back().value < 0)
          throw std::runtime_error("Wolf could not open its assigned evdev node");
        check_node(owned.back().value, node, syspath);
        grants[n++] = owned.back().value;
      }
    }
  }
  auto record = "WOLFFD1 " + family + ' ' + node + ' ' + syspath;
  iovec vec{.iov_base = record.data(), .iov_len = record.size()};
  alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(grants))> control{};
  msghdr message{.msg_iov = &vec, .msg_iovlen = 1, .msg_control = control.data(), .msg_controllen = control.size()};
  auto *header = CMSG_FIRSTHDR(&message);
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  header->cmsg_len = CMSG_LEN(sizeof(grants));
  std::memcpy(CMSG_DATA(header), grants.data(), sizeof(grants));
  if (sendmsg(socket, &message, MSG_NOSIGNAL | MSG_DONTWAIT) != static_cast<ssize_t>(record.size()))
    throw std::runtime_error("failed to transfer assigned controller descriptors");
}

class Exporter {
public:
  Exporter(const immer::box<state::AppState> &state, std::filesystem::path path)
      : state(state), path(std::move(path)), lock_fd(-1),
        listener(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)) {
    struct stat dir {};
    if (geteuid() != 0 || !this->path.is_absolute() || lstat(this->path.parent_path().c_str(), &dir) ||
        !S_ISDIR(dir.st_mode) || dir.st_uid != 0 || (dir.st_mode & 077))
      throw std::runtime_error("controller export requires a private root-owned directory");
    const auto lockfile = this->path.parent_path() / "export.lock";
    lock_fd = Fd(open(lockfile.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (lock_fd.value < 0 || fstat(lock_fd.value, &dir) || !S_ISREG(dir.st_mode) || dir.st_uid != 0 ||
        (dir.st_mode & 077) || flock(lock_fd.value, LOCK_EX | LOCK_NB))
      throw std::runtime_error("cannot exclusively claim the controller export");
    sockaddr_un address{.sun_family = AF_UNIX};
    const auto name = this->path.string();
    if (listener.value < 0 || name.size() >= sizeof(address.sun_path))
      throw std::runtime_error("invalid controller export socket");
    std::memcpy(address.sun_path, name.c_str(), name.size() + 1);
    auto *socket_address = reinterpret_cast<sockaddr *>(&address);
    if (bind(listener.value, socket_address, sizeof(address))) {
      const auto bind_error = errno;
      Fd probe(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
      struct stat old {};
      if (bind_error != EADDRINUSE || lstat(name.c_str(), &old) || !S_ISSOCK(old.st_mode) || old.st_uid != 0 ||
          probe.value < 0 || !connect(probe.value, socket_address, sizeof(address)) || errno != ECONNREFUSED ||
          unlink(name.c_str()) || bind(listener.value, socket_address, sizeof(address)))
        throw std::runtime_error("controller export socket is in use or unsafe");
    }
    try {
      if (chmod(name.c_str(), 0600) || listen(listener.value, 8))
        throw std::runtime_error("cannot listen on controller export socket");
      created.emplace(state->event_bus->register_handler<immer::box<events::DockerContainerCreated>>(
          [this](const immer::box<events::DockerContainerCreated> &ev) {
            std::scoped_lock lock(mutex);
            bindings[ev->session_id] = Binding{ev->session_id, ev->container_id, ev->started_at, ev->init_pid};
          }));
      stopped.emplace(state->event_bus->register_handler<immer::box<events::DockerContainerStopped>>(
          [this](const immer::box<events::DockerContainerStopped> &ev) {
            std::scoped_lock lock(mutex);
            if (auto match = bindings.find(ev->session_id);
                match != bindings.end() && match->second.container == ev->container_id)
              bindings.erase(match);
          }));
      worker = std::jthread([this](std::stop_token stop) { serve(stop); });
    } catch (...) {
      unlink(name.c_str());
      throw;
    }
  }

  ~Exporter() {
    worker.request_stop();
    worker.join();
    unlink(path.c_str());
  }

private:
  bool matches(const Binding &binding) {
    std::scoped_lock lock(mutex);
    const auto entry = bindings.find(binding.lobby);
    return entry != bindings.end() && entry->second == binding;
  }

  std::optional<events::StreamSession> current_session(const Binding &binding) {
    const auto lobby = state::get_lobby_by_id(state->lobbies->load().get(), binding.lobby);
    if (!lobby || lobby->multi_user || !matches(binding))
      return {};
    const auto connected = lobby->connected_sessions->load();
    if (connected->size() != 1)
      return {};
    return state::get_session_by_id(state->running_sessions->load().get(), std::stoull(*(*connected)[0]));
  }

  Watch accept_request(Fd client) {
    timeval timeout{.tv_sec = 1};
    ucred creds{};
    socklen_t len = sizeof(creds);
    if (getsockopt(client.value, SOL_SOCKET, SO_PEERCRED, &creds, &len) || creds.uid != 0 ||
        setsockopt(client.value, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)))
      throw std::runtime_error("controller export requires host root");
    std::array<char, 256> packet{};
    const auto size = recv(client.value, packet.data(), packet.size(), MSG_TRUNC);
    if (size <= 0 || size >= static_cast<ssize_t>(packet.size()))
      throw std::runtime_error("invalid controller request");
    std::istringstream input(std::string(packet.data(), size));
    std::string protocol;
    Binding binding;
    if (!(input >> protocol >> binding.lobby >> binding.container >> binding.pid >> binding.started) ||
        protocol != "WOLFFD1" || binding.pid <= 1 || !(input >> std::ws).eof())
      throw std::runtime_error("malformed controller request");
    const auto session = current_session(binding);
    if (!session)
      throw std::runtime_error("no exact single-client Wolf runner generation");
    const std::scoped_lock lock(session->controller_export->mutex);
    const auto checked = current_session(binding);
    const auto pads = session->joypads->load();
    if (!checked || checked->controller_export != session->controller_export || !pads->find(0))
      throw std::runtime_error("no assigned slot-zero controller");
    const auto pad = *pads->find(0);
    auto family = std::holds_alternative<input::XboxOneJoypad>(*pad) ? "xbox"
                  : std::holds_alternative<input::PS5Joypad>(*pad)   ? "dualsense"
                                                                     : "switch";
    const auto events = std::visit([](const auto &device) { return device.get_udev_events(); }, *pad);
    std::string node, syspath;
    for (const auto &event : events) {
      const auto dev = event.find("DEVNAME");
      if (dev == event.end() || !std::regex_match(dev->second, std::regex("/dev/input/event[0-9]+")) ||
          !event.contains("ID_INPUT_JOYSTICK") || event.at("ID_INPUT_JOYSTICK") != "1")
        continue;
      if (!node.empty())
        throw std::runtime_error("multiple gamepad event nodes for slot zero");
      node = dev->second;
      syspath = event.at("DEVPATH");
    }
    if (node.empty() || !matches(binding))
      throw std::runtime_error("no exact gamepad event node");
    grant(client.value, family, node, syspath);
    session->controller_export->exported_slot_zero = pad;
    return {std::move(client), binding, session->session_id, pad};
  }

  bool valid(const Watch &watch) {
    const auto session = current_session(watch.binding);
    const auto pad = watch.pad.lock();
    if (!session || session->session_id != watch.stream || !pad)
      return false;
    const std::scoped_lock lock(session->controller_export->mutex);
    const auto pads = session->joypads->load();
    return pads->find(0) && *pads->find(0) == pad;
  }

  void serve(std::stop_token stop) {
    std::vector<Watch> watchers;
    while (!stop.stop_requested()) {
      std::vector<pollfd> fds{{.fd = listener.value, .events = POLLIN}};
      for (const auto &watch : watchers)
        fds.push_back({.fd = watch.socket.value, .events = POLLIN});
      if (poll(fds.data(), fds.size(), 100) < 0)
        continue;
      for (std::size_t i = watchers.size(); i > 0; --i) {
        try {
          if (!fds[i].revents && valid(watchers[i - 1]))
            continue;
        } catch (const std::exception &) {
          // Invalid/vanished assignment: close the watch.
        }
        watchers.erase(watchers.begin() + i - 1);
      }
      if (fds[0].revents & POLLIN) {
        Fd client(accept4(listener.value, nullptr, nullptr, SOCK_CLOEXEC));
        if (client.value < 0 || watchers.size() >= 12)
          continue;
        try {
          watchers.push_back(accept_request(std::move(client)));
        } catch (const std::exception &error) {
          logs::log(logs::debug, "[CONTROLLER EXPORT] {}", error.what());
        }
      }
    }
  }

  immer::box<state::AppState> state;
  std::filesystem::path path;
  Fd lock_fd;
  Fd listener;
  std::mutex mutex;
  std::map<std::string, Binding> bindings;
  std::optional<events::EventBusHandlers> created, stopped;
  std::jthread worker;
};
} // namespace

std::shared_ptr<void> start(const immer::box<state::AppState> &state, const std::filesystem::path &path) {
  return std::make_shared<Exporter>(state, path);
}
} // namespace wolf::core::controller_export
#else
std::shared_ptr<void> wolf::core::controller_export::start(const immer::box<state::AppState> &,
                                                           const std::filesystem::path &) {
  throw std::runtime_error("Controller export is Linux-only");
}
#endif
