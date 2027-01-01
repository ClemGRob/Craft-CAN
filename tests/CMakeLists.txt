add_compile_definitions(TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")

function(craftcan_unit_test name library)
  add_executable(${name} unit/${name}.cpp)
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(${name} PRIVATE ${library})
  add_test(NAME ${name} COMMAND ${name})
endfunction()

# Ces tests tournent sur un vcan jetable. Le code 77 signale « ignoré » si vcan est absent.
function(craftcan_vcan_test name library)
  add_executable(${name} vcan/${name}.cpp)
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(${name} PRIVATE ${library})
  add_test(NAME ${name}
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/vcan/with_vcan.sh $<TARGET_FILE:${name}>)
  set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 LABELS vcan TIMEOUT 120)
endfunction()

craftcan_unit_test(test_dbc craftcan_analysis)
craftcan_unit_test(test_edit craftcan_analysis)
craftcan_unit_test(test_trace_file craftcan_service)
craftcan_vcan_test(test_capture craftcan_service)
craftcan_vcan_test(test_replay craftcan_service)

# Protocole complet, à travers le vrai serveur.
find_program(NODE node)
if(NODE)
  add_test(NAME test_protocol COMMAND ${NODE} --test
    ${CMAKE_CURRENT_SOURCE_DIR}/web/protocol.test.mjs)
  set_tests_properties(test_protocol PROPERTIES
    ENVIRONMENT "CRAFT_CAN=$<TARGET_FILE:craft-can>" TIMEOUT 120)

  # Rejeu à travers le protocole, puis parcours complet dans un navigateur.
  foreach(name replay browser)
    add_test(NAME test_${name}_web COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/vcan/with_vcan.sh
      ${NODE} ${CMAKE_CURRENT_SOURCE_DIR}/web/${name}.test.mjs)
    set_tests_properties(test_${name}_web PROPERTIES SKIP_RETURN_CODE 77 LABELS vcan
      ENVIRONMENT "CRAFT_CAN=$<TARGET_FILE:craft-can>" TIMEOUT 120)
  endforeach()
endif()
