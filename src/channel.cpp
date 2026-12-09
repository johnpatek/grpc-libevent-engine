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

#include <event2/event_struct.h>

#include <mutex>
#include <queue>

namespace libevent_engine
{
    struct AsyncChannelRequest
    {
        EventEngine::OnChannelCreated on_channel_created;
        ::grpc::string target;
        std::shared_ptr<::grpc::ChannelCredentials> creds;
        ::grpc::ChannelArguments args;
    };

    class AsyncChannelFactory : public IAsyncChannelFactory, public Closure
    {
    public:
        AsyncChannelFactory(struct ::event_base *base, const std::shared_ptr<Executor> &executor)
            : executor_(executor)
        {
            static struct timeval immediate = {0, 0};
            event_assign(&event_, base, -1, EV_TIMEOUT, OnTimeout, this);
            event_add(&event_, &immediate);
        }

        void CreateChannel(EventEngine::OnChannelCreated on_channel_created,
            const ::grpc::string& target,
            const std::shared_ptr<::grpc::ChannelCredentials> &creds,
            const ::grpc::ChannelArguments& args) override
        {
            std::unique_ptr<AsyncChannelRequest> request = std::make_unique<AsyncChannelRequest>(AsyncChannelRequest{
                std::move(on_channel_created),
                target,
                creds,
                args
            });

            {
                std::lock_guard<std::mutex> lock(mutex_);
                requests_.push(std::move(request));
            }

            if (running_)
            {
                executor_->Execute(this);
            }
        }

        void Run() override
        {
            std::unique_ptr<AsyncChannelRequest> request;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!requests_.empty())
                {
                    request = std::move(requests_.front());
                    requests_.pop();
                }
            }

            if (request)
            {
                absl::StatusOr<std::shared_ptr<::grpc::Channel>> result;
                std::shared_ptr<::grpc::Channel> channel = ::grpc::CreateCustomChannel(request->target, request->creds, request->args);
                if (channel)
                {
                    result = channel;
                }
                else
                {
                    result = absl::InternalError("Failed to create channel");
                }
                request->on_channel_created(result);
            }
        }

    private:
        static void OnTimeout(evutil_socket_t /*fd*/, short /*what*/, void *arg)
        {
            AsyncChannelFactory *self = static_cast<AsyncChannelFactory *>(arg);
            self->Start();
        }

        void Start()
        {
            running_ = true;
            for (int i = 0; i < requests_.size(); ++i)
            {
                executor_->Execute(this);
            }
        }
        struct event event_;
        bool running_ = false;
        std::mutex mutex_;
        std::queue<std::unique_ptr<AsyncChannelRequest>> requests_;
        std::shared_ptr<Executor> executor_;
    };

    std::unique_ptr<IAsyncChannelFactory> NewAsyncChannelFactory(struct event_base *base, const std::shared_ptr<Executor> &executor)
    {
        return std::make_unique<AsyncChannelFactory>(base, executor);
    }
}