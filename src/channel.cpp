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