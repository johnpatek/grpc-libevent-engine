# Libevent gRPC Event Engine

Libevent implementation of the [gRPC event engine](https://grpc.github.io/grpc/core/classgrpc__event__engine_1_1experimental_1_1_event_engine.html).

## About

The `grpc_event_engine` namespace exposes the `EventEngine` interface, 
which provides hooks for low level networking and scheduling. For most 
use cases, the default implementation is sufficient. But for projects 
that have use other IO frameworks such as Libevent, the event loop is 
forced to compete with gRPC for CPU and memory. This implementation of 
the `EventEngine` allows gRPC to be controlled from the Libevent event 
loop, using interfaces such as `bufferevent` and `evconnlistener`.
