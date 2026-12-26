# The browser extension's own checks. They need Node.js, which nothing else here does.
find_program(ROOMMATE_NODE NAMES node)
if(ROOMMATE_NODE)
  add_test(NAME browser_extension COMMAND ${ROOMMATE_NODE} --test ${CMAKE_CURRENT_SOURCE_DIR}/link.test.mjs ${CMAKE_CURRENT_SOURCE_DIR}/rule.test.mjs)
endif()
