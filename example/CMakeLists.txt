add_library(example_proto_generated OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/service.proto)
target_link_libraries(example_proto_generated PUBLIC protobuf::libprotobuf gRPC::grpc++)

protobuf_generate(TARGET example_proto_generated)

protobuf_generate(
    TARGET example_proto_generated
    LANGUAGE grpc
    PLUGIN "protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>"
    GENERATE_EXTENSIONS .grpc.pb.h .grpc.pb.cc)

add_executable(client ${CMAKE_CURRENT_SOURCE_DIR}/client.cpp)
target_include_directories(client PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(client PRIVATE example_proto_generated libevent_grpc)

add_executable(server ${CMAKE_CURRENT_SOURCE_DIR}/server.cpp)
target_include_directories(server PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(server PRIVATE example_proto_generated libevent_grpc)
