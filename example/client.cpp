#include <service.grpc.pb.h>

#include <grpcpp/grpcpp.h>

#include <libevent_engine.h>

#include <event2/event.h>
#include <event2/event_struct.h>
#include <event2/thread.h>

#include <thread>

// this event is used to break the loop.
static struct event ev;

/**
 * Simple request/response using a gRPC channel. In most cases 
 * the callback interface will be used, but for simplicity this 
 * example will use a blocking request. Other optimizations and 
 * error handling are omitted for brevity.
 */
static void on_channel_created(absl::StatusOr<std::shared_ptr<grpc::Channel>> channel_or)
{
    const struct timeval immediate = {0, 0};
    if (channel_or.ok())
    {
        auto stub = example::Greeter::NewStub(channel_or.value());
        grpc::ClientContext context;
        example::HelloRequest request;
        request.set_name("world");
        example::HelloReply reply;
        stub->SayHello(&context, request, &reply);
        std::cerr << "reply received: " << reply.message() << std::endl;
    }
    event_add(&ev, &immediate);
}

static void on_event(evutil_socket_t /*fd*/, short /*what*/, void *arg)
{
    event_base *base = static_cast<event_base *>(arg);
    event_base_loopbreak(base);
}

int main()
{
    evthread_use_pthreads();
    std::unique_ptr<struct event_base, decltype(&event_base_free)> base(event_base_new(), &event_base_free);
    std::shared_ptr<libevent_engine::EventEngine> engine = libevent_engine::CreateEventEngine(base.get(), libevent_engine::CreateExecutor());
    int result;
    event_assign(&ev, base.get(), -1, 0, on_event, base.get());
    
    // create the channel asynchronously so we can still get to the event loop
    engine->CreateChannelAsync(
        on_channel_created,
        "127.0.0.1:50051",
        grpc::InsecureChannelCredentials());
    
    // blocks here
    result = event_base_loop(base.get(), EVLOOP_NO_EXIT_ON_EMPTY);
    libevent_global_shutdown();
    return result;
}