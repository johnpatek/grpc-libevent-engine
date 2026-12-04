#include <service.grpc.pb.h>

#include <grpcpp/grpcpp.h>

#include <libevent_engine.h>

#include <event2/event.h>
#include <event2/event_struct.h>
#include <event2/thread.h>

#include <thread>

/**
 * Simple request/response using a gRPC channel. In most cases 
 * the callback interface will be used, but for simplicity this 
 * example will use a blocking request. Other optimizations and 
 * error handling are omitted for brevity.
 */
static void client_thread(evutil_socket_t fd)
{
    uint8_t flag;
    // blocks until the event base has started
    read(fd, &flag, sizeof(flag));

    // For multiple requests, the channel should be reused.
    auto stub = example::Greeter::NewStub(grpc::CreateChannel("127.0.0.1:50051", grpc::InsecureChannelCredentials()));
    grpc::ClientContext context;
    example::HelloRequest request;
    request.set_name("world");
    example::HelloReply reply;
    stub->SayHello(&context, request, &reply);
    std::cerr << "reply received: " << reply.message() << std::endl;
    
    // tell the event base we are done
    write(fd, &flag, sizeof(flag));
}

int main(int argc, char** argv)
{
    evthread_use_pthreads();
    std::unique_ptr<struct event_base, decltype(&event_base_free)> base(event_base_new(), &event_base_free);
    grpc_event_engine::experimental::SetDefaultEventEngine(
        libevent_engine::CreateEventEngine(base.get(), 
        libevent_engine::CreateExecutor()));
    evutil_socket_t pair[2];
    int result(-1);

    if(evutil_socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0)
    {
        /**
         * The main thread will be used for the event loop. The gRPC client 
         * will run on a separate thread since the event loop blocks when it 
         * is running. A socketpair will be used for communication between the 
         * threads. This is unpleasant, but in most cases the gRPC client will 
         * run on a separate thread anyway.
         */
        struct event writable;
        struct event readable;
        event_assign(&writable, base.get(), pair[0], EV_WRITE, [](evutil_socket_t fd, short /*unused*/, void *arg)
        {
            const uint8_t flag = 1;
            // tell the client thread that the event base has started
            write(fd, &flag, sizeof(flag));
        }, event_self_cbarg());
        event_assign(&readable, base.get(), pair[0], EV_READ, [](evutil_socket_t fd, short /*unused*/, void *arg)
        {
            uint8_t flag;
            // wait for the client thread to signal that it is done
            read(fd, &flag, sizeof(flag));
            struct event_base *base = event_get_base((struct event*)arg);
            // break the event loop to allow the program to exit
            event_base_loopbreak(base);
        }, event_self_cbarg());

        // Start client stuff on a separate thread
        std::thread(client_thread, pair[1]).detach();

        event_add(&writable, nullptr);
        event_add(&readable, nullptr);
        // Blocks main thread
        result = event_base_dispatch(base.get());
    }

    libevent_global_shutdown();
    return result;
}