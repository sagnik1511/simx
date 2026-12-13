// Compiled only into order-transport-sharded, after its socket-loop helpers.

std::array<Socket, 2> openShardSockets() {
  int peers[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, peers) != 0) {
    socketError("Open gateway shard control socket");
  }
  return {Socket(peers[0]), Socket(peers[1])};
}

struct GatewayShard {
  OrderChannel orders = OrderChannel::create();
  OrderResponseChannel replies = OrderResponseChannel::create();
  std::array<Socket, 2> controls = openShardSockets();
  std::future<void> loop;
  std::atomic<bool> replyWake{false};

  ~GatewayShard() {
    if (loop.valid()) {
      shutdown(controls[0].get(), SHUT_RDWR);
      loop.wait();
    }
  }
};

template <std::size_t Workers>
void sequenceOrders(int control, int responseControl, OrderChannel &orders,
                    OrderResponseChannel &responses,
                    std::array<GatewayShard, Workers> &shards) {
  std::array<pollfd, Workers + 2> peers{
      {{control, POLLIN, 0}, {responseControl, POLLIN, 0}}};
  for (std::size_t index = 0; index < Workers; ++index) {
    peers[index + 2] = {shards[index].controls[0].get(), POLLIN, 0};
  }
  auto nextControlCheck = Clock::time_point::min();
  std::array<std::optional<OrderCommand>, Workers> heads;
  std::optional<OrderEvent> pendingReply;
  std::uint64_t sequence = 0;
  unsigned idleSpins = 0;
  unsigned controlChecks = 63;
  constexpr auto idlePause = std::chrono::microseconds(70);

  for (;;) {
    if (++controlChecks == 64) {
      controlChecks = 0;
      if (const auto now = Clock::now(); now >= nextControlCheck) {
        if (waitForEvents(peers.data(), peers.size(), 0) != 0) {
          return;
        }
        nextControlCheck = now + std::chrono::microseconds(100);
      }
    }

    bool worked = false;
    for (std::size_t count = 0; count < 16; ++count) {
      if (!pendingReply) {
        OrderEvent reply;
        if (!responses.tryReceive(reply)) {
          break;
        }
        pendingReply = reply;
      }
      const auto shard = pendingReply->sessionId >> workerShift<Workers>;
      auto reply = *pendingReply;
      reply.sessionId &= localSessionMask<Workers>;
      if (!shards[shard].replies.trySend(reply)) {
        break;
      }
      if (shards[shard].replyWake.exchange(false, std::memory_order_acq_rel)) {
        const char notification = 1;
        ssize_t sent;
        do {
          sent = send(shards[shard].controls[0].get(), &notification, 1, MSG_DONTWAIT | MSG_NOSIGNAL);
        } while (sent < 0 && errno == EINTR);
      }
      pendingReply.reset();
      worked = true;
    }
    for (std::size_t count = 0; count < 16; ++count) {
      // Compare visible heads only. Each socket loop retains its own FIFO.
      std::size_t shard = Workers;
      for (std::size_t index = 0; index < Workers; ++index) {
        if (!heads[index]) {
          OrderCommand command;
          if (shards[index].orders.tryReceive(command)) {
            heads[index] = command;
          }
        }
        if (heads[index] &&
            (shard == Workers ||
             heads[index]->gatewayReceiveNs < heads[shard]->gatewayReceiveNs)) {
          shard = index;
        }
      }
      if (shard == Workers) {
        break;
      }
      auto command = *heads[shard];
      command.ingressSequence = sequence + 1;
      command.sessionId |= static_cast<std::uint32_t>(shard)
                           << workerShift<Workers>;
      if (!orders.trySend(command)) {
        break;
      }
      heads[shard].reset();
      ++sequence;
      worked = true;
    }

    if (worked) {
      idleSpins = 0;
    } else if (++idleSpins == 64) {
      idleSpins = 0;
      std::this_thread::sleep_for(idlePause);
    }
  }
}

template <std::size_t Workers>
void runShards(int listener, int control, OrderChannel &orders,
               const std::vector<ParticipantCredential> &credentials,
               OrderResponseChannel &responses, int responseControl) {
  ClientCounts<Workers> counts;
  for (auto &count : counts) {
    std::atomic_init(&count, std::size_t{0});
  }
  std::array<GatewayShard, Workers> shards;
  for (std::size_t index = 0; index < shards.size(); ++index) {
    auto &shard = shards[index];
    shard.loop = std::async(std::launch::async, [&, index] {
      auto &local = shards[index];
      Socket controlSocket(std::move(local.controls[1]));
      GatewayOptions options;
      const auto total = options.maxClients;
      options.maxClients = total / Workers + (index < total % Workers);
      runSocketLoop(listener, controlSocket.get(), local.orders, credentials, options,
                    &local.replies, -1, orders, counts, index, local.replyWake);
    });
  }
  sequenceOrders(control, responseControl, orders, responses, shards);
  for (auto &shard : shards) {
    shutdown(shard.controls[0].get(), SHUT_RDWR);
  }
  for (auto &shard : shards) {
    shard.loop.get();
  }
}

} // namespace

void runShardedOrderGateway(
    int listener, int control, OrderChannel &orders,
    const std::vector<ParticipantCredential> &credentials,
    OrderResponseChannel &responses, int responseControl, std::size_t workers) {
  if (workers == 2) {
    runShards<2>(listener, control, orders, credentials, responses,
                 responseControl);
  } else if (workers == 3) {
    runShards<3>(listener, control, orders, credentials, responses,
                 responseControl);
  } else {
    throw std::invalid_argument("Expected two or three gateway workers");
  }
}
