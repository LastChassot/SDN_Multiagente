idf_component_register(
    SRCS "main.c"
         "src/mesh_network.cpp"
         "src/sdn_consensus.cpp"
         "src/sdn_control_plane.c"
         "src/sdn_data_plane.cpp"
         "src/sdn_flow_table.cpp"
         "src/demo_functions.cpp"
         "src/mas_agent.c"
         "src/mas_cli.c"
    INCLUDE_DIRS "." "include")

# Suprime aviso de format para uint32_t vs unsigned int no ESP-IDF Xtensa
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format -Wno-missing-field-initializers)
