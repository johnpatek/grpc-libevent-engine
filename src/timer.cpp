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

#include <event2/bufferevent.h>
#include <event2/event.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <utility>

/**
 * TODO: this is another example of using botslop unabashedly to get 
 * the basic implementation done. I would never write anything like 
 * this. I will make this better later.
 */
namespace libevent_engine
{
    struct CallbackContext
    {
        ITimer *timer;
        intptr_t handle;
    };

    struct Entry
    {
        virtual ~Entry()
        {
            if (timeout_event != nullptr)
            {
                evtimer_del(timeout_event);
                event_free(timeout_event);
            }
            if (bev != nullptr)
            {
                bufferevent_free(bev);
            }
            delete context;
        }

        /**
         * TODO: Figure out if these are needed in the base Entry class.
         */
        event *timeout_event = nullptr;
        bufferevent *bev = nullptr;
        CallbackContext *context = nullptr;
    };

    struct TaskEntry final : Entry
    {
        Closure *closure = nullptr;
        absl::AnyInvocable<void()> invocable;
    };

    struct ConnectEntry final : Entry
    {
        OnConnectCallback callback;
        MemoryAllocator allocator;
    };

    timeval DurationToTimeval(Duration duration)
    {
        timeval tv{};
        if (duration <= Duration::zero())
        {
            return tv;
        }
        auto seconds = std::chrono::duration_cast<std::chrono::seconds>(duration);
        duration -= seconds;
        tv.tv_sec = static_cast<long>(seconds.count());
        tv.tv_usec = static_cast<decltype(tv.tv_usec)>(
            std::chrono::duration_cast<std::chrono::microseconds>(duration).count());
        return tv;
    }

    absl::Status BuffereventStatus(short what)
    {
        if ((what & BEV_EVENT_TIMEOUT) != 0)
        {
            return absl::DeadlineExceededError("connection attempt timed out");
        }
        return absl::UnavailableError("connection attempt failed");
    }

    class Timer : public ITimer
    {
    public:
        Timer(struct event_base *base, const std::shared_ptr<Executor> &executor)
            : base_(base), executor_(executor)
        {
        }

        ~Timer() override
        {
            std::lock_guard<std::mutex> lock(mutex_);
            entries_.clear();
        }

        ConnectionHandle StartConnect(OnConnectCallback on_connect,
                                      const ResolvedAddress &addr,
                                      MemoryAllocator memory_allocator,
                                      Duration timeout) override
        {
            intptr_t handle = NextHandle();
            auto entry = std::make_unique<ConnectEntry>();
            entry->callback = std::move(on_connect);
            entry->allocator = std::move(memory_allocator);
            entry->context = new CallbackContext{this, handle};

            entry->bev = bufferevent_socket_new(base_, -1, 0);
            if (entry->bev == nullptr)
            {
                OnConnectCallback callback = std::move(entry->callback);
                executor_->Execute([callback = std::move(callback)]() mutable
                                   { callback(absl::UnavailableError("failed to create connection")); });
                return InvalidConnectionHandle();
            }
            bufferevent_setcb(entry->bev, nullptr, nullptr,
                              &Timer::ConnectEventCallback, entry->context);

            entry->timeout_event = evtimer_new(base_, &Timer::ConnectTimeoutCallback,
                                               entry->context);
            if (entry->timeout_event == nullptr)
            {
                OnConnectCallback callback = std::move(entry->callback);
                executor_->Execute([callback = std::move(callback)]() mutable
                                   { callback(absl::UnavailableError("failed to create connection timer")); });
                return InvalidConnectionHandle();
            }

            bufferevent *bev = entry->bev;
            event *timeout_event = entry->timeout_event;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                entries_.emplace(handle, std::move(entry));
            }

            timeval tv = DurationToTimeval(timeout);
            if (event_add(timeout_event, &tv) != 0)
            {
                OnConnectFinished(handle,
                                  absl::UnavailableError("failed to schedule connection timer"));
                return InvalidConnectionHandle();
            }

            if (bufferevent_socket_connect(bev, addr.address(),
                                           static_cast<int>(addr.size())) != 0)
            {
                OnConnectFinished(handle,
                                  absl::UnavailableError("failed to start connection"));
                return InvalidConnectionHandle();
            }

            ConnectionHandle result;
            result.keys[0] = handle;
            result.keys[1] = MagicFor(handle);
            return result;
        }

        TaskHandle StartClosure(Closure *closure, Duration timeout) override
        {
            return StartTask(closure, {}, timeout);
        }

        TaskHandle StartClosure(absl::AnyInvocable<void()> closure,
                                Duration timeout) override
        {
            return StartTask(nullptr, std::move(closure), timeout);
        }

        bool Cancel(intptr_t handle[2]) override
        {
            if (handle == nullptr ||
                handle[0] == 0 ||
                handle[1] != MagicFor(handle[0]))
            {
                return false;
            }
            std::unique_ptr<Entry> removed;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto it = entries_.find(handle[0]);
                if (it == entries_.end())
                {
                    return false;
                }
                removed = std::move(it->second);
                entries_.erase(it);
            }
            return true;
        }

    private:
        TaskHandle StartTask(Closure *closure,
                             absl::AnyInvocable<void()> invocable,
                             Duration timeout)
        {
            intptr_t handle = NextHandle();
            auto entry = std::make_unique<TaskEntry>();
            entry->closure = closure;
            entry->invocable = std::move(invocable);
            entry->context = new CallbackContext{this, handle};
            entry->timeout_event =
                evtimer_new(base_, &Timer::TaskTimeoutCallback, entry->context);

            if (entry->timeout_event == nullptr)
            {
                if (closure != nullptr)
                {
                    executor_->Execute(closure);
                }
                else
                {
                    executor_->Execute(std::move(entry->invocable));
                }
                return InvalidTaskHandle();
            }

            timeval tv = DurationToTimeval(timeout);
            if (event_add(entry->timeout_event, &tv) != 0)
            {
                if (closure != nullptr)
                {
                    executor_->Execute(closure);
                }
                else
                {
                    executor_->Execute(std::move(entry->invocable));
                }
                return InvalidTaskHandle();
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                entries_.emplace(handle, std::move(entry));
            }

            TaskHandle result;
            result.keys[0] = handle;
            result.keys[1] = MagicFor(handle);
            return result;
        }

        static ConnectionHandle InvalidConnectionHandle()
        {
            ConnectionHandle handle;
            handle.keys[0] = 0;
            handle.keys[1] = 0;
            return handle;
        }

        static TaskHandle InvalidTaskHandle()
        {
            TaskHandle handle;
            handle.keys[0] = 0;
            handle.keys[1] = 0;
            return handle;
        }

        intptr_t NextHandle()
        {
            intptr_t handle = next_handle_.fetch_add(1, std::memory_order_relaxed);
            if (handle == 0)
            {
                handle = next_handle_.fetch_add(1, std::memory_order_relaxed);
            }
            return handle;
        }

        static intptr_t MagicFor(intptr_t handle)
        {
            return handle ^ static_cast<intptr_t>(0x5a5a5a5a);
        }

        static void TaskTimeoutCallback(evutil_socket_t, short, void *arg)
        {
            auto *context = static_cast<CallbackContext *>(arg);
            static_cast<Timer *>(context->timer)->OnTaskTimeout(context->handle);
        }

        void OnTaskTimeout(intptr_t handle)
        {
            std::unique_ptr<Entry> removed;
            Closure *closure = nullptr;
            absl::AnyInvocable<void()> invocable;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto it = entries_.find(handle);
                if (it == entries_.end())
                {
                    return;
                }
                auto *task = static_cast<TaskEntry *>(it->second.get());
                closure = task->closure;
                invocable = std::move(task->invocable);
                removed = std::move(it->second);
                entries_.erase(it);
            }

            if (closure != nullptr)
            {
                executor_->Execute(closure);
            }
            else
            {
                executor_->Execute(std::move(invocable));
            }
            removed.reset();
        }

        static void ConnectTimeoutCallback(evutil_socket_t, short, void *arg)
        {
            auto *context = static_cast<CallbackContext *>(arg);
            static_cast<Timer *>(context->timer)->OnConnectFinished(context->handle,
                                              absl::DeadlineExceededError("connection attempt timed out"));
        }

        static void ConnectEventCallback(struct bufferevent *bev, short what, void *arg)
        {
            auto *context = static_cast<CallbackContext *>(arg);
            if ((what & BEV_EVENT_CONNECTED) != 0)
            {
                static_cast<Timer *>(context->timer)->OnConnectConnected(context->handle, bev);
            }
            else
            {
                static_cast<Timer *>(context->timer)->OnConnectFinished(context->handle,
                                                  BuffereventStatus(what));
            }
        }

        void OnConnectConnected(intptr_t handle, bufferevent *bev)
        {
            std::unique_ptr<Entry> removed;
            OnConnectCallback callback;
            MemoryAllocator allocator;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto it = entries_.find(handle);
                if (it == entries_.end())
                {
                    return;
                }
                auto *connect = static_cast<ConnectEntry *>(it->second.get());
                callback = std::move(connect->callback);
                allocator = std::move(connect->allocator);
                removed = std::move(it->second);
                entries_.erase(it);
            }

            intptr_t fd = bufferevent_getfd(bev);
            bufferevent_setfd(bev, -1);
            bufferevent_disable(bev, EV_READ | EV_WRITE);
            removed.reset();

            std::unique_ptr<IEndpoint> endpoint =
                ConnectEndpoint(base_, executor_, fd, std::move(allocator));
            executor_->Execute([callback = std::move(callback),
                                endpoint = std::move(endpoint)]() mutable
                               { callback(std::move(endpoint)); });
        }

        void OnConnectFinished(intptr_t handle, absl::Status status)
        {
            std::unique_ptr<Entry> removed;
            OnConnectCallback callback;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto it = entries_.find(handle);
                if (it == entries_.end())
                {
                    return;
                }
                auto *connect = static_cast<ConnectEntry *>(it->second.get());
                callback = std::move(connect->callback);
                removed = std::move(it->second);
                entries_.erase(it);
            }

            executor_->Execute([callback = std::move(callback),
                                status = std::move(status)]() mutable
                               { callback(status); });
            removed.reset();
        }

        struct event_base *base_;
        std::shared_ptr<Executor> executor_;
        std::atomic<intptr_t> next_handle_{1};
        std::mutex mutex_;
        std::unordered_map<intptr_t, std::unique_ptr<Entry>> entries_;
    };

    std::unique_ptr<ITimer> NewTimer(struct event_base *base,
                                     const std::shared_ptr<Executor> &executor)
    {
        if (base == nullptr)
        {
            return nullptr;
        }
        return std::make_unique<Timer>(base, executor);
    }
}