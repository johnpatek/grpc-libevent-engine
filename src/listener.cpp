/*
 * Copyright 2026 John R Patek Sr
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include <internal.hpp>

#include <event2/listener.h>

#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <queue>
#include <mutex>

namespace libevent_engine
{
    class Acceptor : public Closure
    {
    public:
        struct Item
        {
            std::unique_ptr<IEndpoint> endpoint;
            MemoryAllocator memory_allocator;
        };
        Acceptor(const std::shared_ptr<Executor> &executor, AcceptCallback on_accept)
            : executor_(executor),
              on_accept_(std::move(on_accept))
        {
        }

        void Run() override
        {
            Item item;
            pop(item);
            on_accept_(std::move(item.endpoint), std::move(item.memory_allocator));
        }

        void Push(std::unique_ptr<IEndpoint> endpoint, MemoryAllocator memory_allocator)
        {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                queue_.push(Item{std::move(endpoint), std::move(memory_allocator)});
            }
            executor_->Execute(this);
        }

    private:
        void pop(Item &item)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            item = std::move(queue_.front());
            queue_.pop();
        }
        std::mutex mutex_;
        std::queue<Item> queue_;
        std::shared_ptr<Executor> executor_;
        AcceptCallback on_accept_;
    };

    class Listener : public IListener
    {
    public:
        Listener(struct event_base *base, const std::shared_ptr<Executor> &executor, AcceptCallback on_accept, absl::AnyInvocable<void(absl::Status)> on_shutdown, std::unique_ptr<MemoryAllocatorFactory> memory_allocator_factory)
            : base_(base),
              executor_(executor),
              acceptor_(std::make_unique<Acceptor>(executor, std::move(on_accept))),
              on_shutdown_(std::move(on_shutdown)),
              memory_allocator_factory_(std::move(memory_allocator_factory))
        {
        }

        ~Listener() override
        {
            on_shutdown_(absl::OkStatus());
        }

        absl::StatusOr<int> Bind(const ResolvedAddress &addr) override
        {
            std::unique_ptr<struct evconnlistener, decltype(&evconnlistener_free)> listener{nullptr, &evconnlistener_free};
            listener.reset(evconnlistener_new_bind(base_, ListenerCallback, this, LEV_OPT_CLOSE_ON_FREE | LEV_OPT_DISABLED, -1, addr.address(), addr.size()));
            if (listener == nullptr)
            {
                return absl::InternalError(std::string("evconnlistener_new_bind failed: ") + std::strerror(errno));
            }

            const evutil_socket_t fd = evconnlistener_get_fd(listener.get());
            if (fd < 0)
            {
                return absl::InternalError("evconnlistener_get_fd failed");
            }

            sockaddr_storage storage{};
            socklen_t storage_len = sizeof(storage);
            if (getsockname(fd, reinterpret_cast<sockaddr *>(&storage), &storage_len) != 0)
            {
                return absl::InternalError(std::string("getsockname failed: ") + std::strerror(errno));
            }

            int port = 0;
            if (storage.ss_family == AF_INET)
            {
                port = ntohs(reinterpret_cast<const sockaddr_in *>(&storage)->sin_port);
            }
            else if (storage.ss_family == AF_INET6)
            {
                port = ntohs(reinterpret_cast<const sockaddr_in6 *>(&storage)->sin6_port);
            }
            else
            {
                return absl::InternalError("unsupported socket family for listener");
            }

            listeners_.push_back(std::move(listener));
            return port;
        }

        absl::Status Start() override
        {
            for (auto &listener : listeners_)
            {
                evconnlistener_enable(listener.get());
            }
            return absl::OkStatus();
        }

    private:
        static void ListenerCallback(struct evconnlistener */*listener*/, evutil_socket_t fd, struct sockaddr */*addr*/, int /*socklen*/, void *arg)
        {
            Listener *self = static_cast<Listener *>(arg);
            std::unique_ptr<IEndpoint> endpoint = AcceptEndpoint(self->base_, self->executor_, fd, self->memory_allocator_factory_.get());
            const std::string allocator_name = "accepted-endpoint-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
            self->acceptor_->Push(std::move(endpoint), self->memory_allocator_factory_->CreateMemoryAllocator(allocator_name));
        }
        struct event_base *base_;
        std::vector<std::unique_ptr<struct evconnlistener, decltype(&evconnlistener_free)>> listeners_;
        std::shared_ptr<Executor> executor_;
        std::unique_ptr<Acceptor> acceptor_;
        absl::AnyInvocable<void(absl::Status)> on_shutdown_;
        std::unique_ptr<MemoryAllocatorFactory> memory_allocator_factory_;
    };

    std::unique_ptr<IListener> NewListener(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor,
        AcceptCallback on_accept,
        absl::AnyInvocable<void(absl::Status)> on_shutdown,
        std::unique_ptr<MemoryAllocatorFactory> memory_allocator_factory)
    {
        return std::make_unique<Listener>(base, executor, std::move(on_accept), std::move(on_shutdown), std::move(memory_allocator_factory));
    }
}