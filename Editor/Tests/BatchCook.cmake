string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef id)
set(project "${WORK}/batch-${id}")
file(MAKE_DIRECTORY "${project}/Art")
file(WRITE "${project}/Test.fndoc" [=[{"format":"Foundation Scene","version":1,"assetFolder":"Art"}]=])
file(WRITE "${project}/Art/Controller.lua" "return { fields = { speed = 5 } }")
file(WRITE "${project}/Art/Triangle.gltf" [=[
{"asset":{"version":"2.0"},"buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}],
"bufferViews":[{"buffer":0,"byteLength":36}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0}
]=])
file(COPY_FILE "${CMAKE_CURRENT_LIST_DIR}/../Manual/Examples/Marble/Assets/Audio/Impact.wav" "${project}/Art/Impact.wav")
set(ENV{SDL_VIDEO_DRIVER} "no-video-driver")
function(run expected)
    execute_process(COMMAND "${EDITOR}" --batchmode ${ARGN} WORKING_DIRECTORY "${project}" RESULT_VARIABLE code
        OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 60)
    if(NOT "${code}" STREQUAL "${expected}")
        message(FATAL_ERROR "Editor batch returned ${code}, expected ${expected}\n${output}\n${errors}")
    endif()
endfunction()
run(0 Test.fndoc)
file(GLOB products "${project}/Library/PCVK-v4/*.mesh")
if(NOT products OR NOT EXISTS "${project}/Art/Controller.lua.meta")
    message(FATAL_ERROR "Missing geometry product or Lua asset sidecar")
endif()
file(TIMESTAMP "${products}" before "%s.%f")
run(0 Test.fndoc)
file(TIMESTAMP "${products}" after "%s.%f")
if(NOT before STREQUAL after)
    message(FATAL_ERROR "Warm batch cook rewrote cached geometry")
endif()
if(NOT EXISTS "${project}/Art/Impact.wav.meta")
    message(FATAL_ERROR "Missing WAV asset sidecar")
endif()

# No video driver or GPU is needed to author, fit and simulate the project.
function(job expected json)
    file(WRITE "${project}/job.json" "${json}")
    execute_process(COMMAND "${EDITOR}" --job Test.fndoc job.json WORKING_DIRECTORY "${project}"
        RESULT_VARIABLE code OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 60)
    if(NOT "${code}" STREQUAL "${expected}")
        message(FATAL_ERROR "Scene job returned ${code}, expected ${expected}\n${output}\n${errors}")
    endif()
    string(JSON ok GET "${output}" ok)
    if((ok AND expected) OR (NOT ok AND NOT expected))
        message(FATAL_ERROR "Unexpected scene job report: ${output}")
    endif()
    set(report "${output}" PARENT_SCOPE)
endfunction()
file(WRITE "${project}/Art/Controller.lua" [=[
local game = require("foundation")
return {
    fields = { speed = 5, target = {type="Node"} },
    start = function(self) game.bind_action("go", {"G"}, "Go") end,
    fixed_update = function(self, dt)
        if game.down("go") then game.set_local_pose(self.target, self.speed, 0, 0) end
    end
}
]=])
# The logical lattice spans billions of vertices. Inventory reports only
# the two occupied base cells and their sixteen distinct corners.
job(0 [=[{
    "place":[{"asset":"Triangle.gltf","at":[0,0,0],"name":"Local"}],
    "fitProbes":[{"spacing":1,"lower":[-4000,-4000,-4000],"upper":[-3999,-3999,-3999],"maxLevel":0},
                 {"node":"Local","lower":[0,0,0],"upper":[1,1,1],"maxLevel":0}]
}]=])
string(JSON probes GET "${report}" probeField base)
string(JSON cells GET "${report}" probeField cells)
string(JSON tiles GET "${report}" probeField tiles)
string(JSON nx GET "${report}" probeField counts 0)
if(NOT probes EQUAL 16 OR NOT cells EQUAL 2 OR NOT tiles EQUAL 2 OR NOT nx EQUAL 4002)
    message(FATAL_ERROR "Unexpected sparse probe inventory: ${report}")
endif()
job(0 [=[{
    "place":[{"asset":"Triangle.gltf","at":[0,0,0],"name":"Marker"}],
    "attach":[{"node":"Marker","script":"Controller.lua","fields":{"target":"Marker","speed":7}}],
    "fitProbes":{"spacing":0.5},"play":[{"ticks":2,"input":{"go":1},"watch":["Marker"]}],"save":true
}]=])
string(JSON x GET "${report}" play 0 nodes 0 position 0)
string(JSON probes GET "${report}" probeField base)
if(NOT x EQUAL 7 OR probes LESS 8)
    message(FATAL_ERROR "Unexpected Play or probe state: ${report}")
endif()
file(SHA256 "${project}/Test.fndoc" saved)
job(0 [=[{"attach":[{"node":"Marker","script":"Controller.lua"}],
          "play":[{"ticks":0,"watch":["Marker"]},{"ticks":1,"input":{"go":1},"watch":["Marker"]}]}]=])
string(JSON start GET "${report}" play 0 nodes 0 position 0)
string(JSON x GET "${report}" play 1 nodes 0 position 0)
string(JSON components LENGTH "${report}" components)
if(start EQUAL 7 OR NOT x EQUAL 7 OR NOT components EQUAL 1)
    message(FATAL_ERROR "Play pose leaked into Edit or refreshed binding changed: ${report}")
endif()
file(COPY_FILE "${CMAKE_CURRENT_LIST_DIR}/../Manual/Examples/FoxStage/Assets/Fox.glb" "${project}/Art/Fox.glb")
job(0 [=[{"place":[{"asset":"Fox.glb","at":[1,0,1]}],"fitProbes":{"spacing":2}}]=])
string(JSON count GET "${report}" instances)
if(count LESS 2)
    message(FATAL_ERROR "Expected skinned geometry alongside the original marker")
endif()
job(1 [=[{"save":true,"play":[{"ticks":1,"input":{"typo":1}}]}]=])
job(1 [=[{"save":true,"attach":[{"node":"Marker","script":"Controller.lua","fields":{"bad":1}}]}]=])
job(1 [=[{"save":true,"fitProbes":{"spacing":0}}]=])
job(1 [=[{"save":true,"bake":["unknown"]}]=])
job(1 [=[{"save":true,"place":[{"asset":"Triangle.gltf","at":[0,0,0],"name":"Marker"}],
          "play":[{"ticks":1,"watch":["Marker"]}]}]=])
file(WRITE "${project}/Art/Controller.lua" [=[
return {fields={speed=5, target={type="Node"}}, update=function() error("callback failed") end}
]=])
job(1 [=[{"save":true,"play":[{"ticks":1}]}]=])
string(JSON reason GET "${report}" error)
if(NOT reason MATCHES "callback failed")
    message(FATAL_ERROR "Missing Lua runtime diagnostic: ${reason}")
endif()
file(SHA256 "${project}/Test.fndoc" after)
if(NOT saved STREQUAL after)
    message(FATAL_ERROR "Read-only or failed job changed the authored scene")
endif()
# One sparse POSITION delta lifts the second vertex by two units. A shared mesh
# has two different starting expressions and a clip with only a weights channel.
file(WRITE "${project}/Art/Lift.gltf" [=[
{"asset":{"version":"2.0"},"buffers":[{"byteLength":68,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAQAAAAAAAAAAAAAAAAAAQAAAAAAAAIA/AAAAAAAAgD8="}],
"bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":1},
{"buffer":0,"byteOffset":40,"byteLength":12},{"buffer":0,"byteOffset":52,"byteLength":8},{"buffer":0,"byteOffset":60,"byteLength":8}],
"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
{"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[0,0,2],
"sparse":{"count":1,"indices":{"bufferView":1,"componentType":5121},"values":{"bufferView":2}}},
{"bufferView":3,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},
{"bufferView":4,"componentType":5126,"count":2,"type":"SCALAR"}],
"meshes":[{"weights":[0.25],"extras":{"targetNames":["Lift"]},"primitives":[{"attributes":{"POSITION":0},"targets":[{"POSITION":1}]}]}],
"nodes":[{"name":"First","mesh":0},{"name":"Second","mesh":0,"weights":[0.75]}],"scenes":[{"nodes":[0,1]}],"scene":0,
"animations":[{"name":"Raise","channels":[{"sampler":0,"target":{"node":0,"path":"weights"}}],"samplers":[{"input":2,"output":3}]}]}
]=])
job(0 [=[{"place":[{"asset":"Lift.gltf"}],"play":[{"ticks":0,"watch":["First","Second"]}]}]=])
string(JSON first GET "${report}" play 0 nodes 0 shapeKeys Lift)
string(JSON second GET "${report}" play 0 nodes 1 shapeKeys Lift)
string(JSON height GET "${report}" bounds upper 2)
file(READ "${project}/Art/Lift.gltf.meta" catalog)
if(NOT first EQUAL 0.25 OR NOT second EQUAL 0.75 OR NOT height EQUAL 1.5 OR NOT catalog MATCHES "Raise")
    message(FATAL_ERROR "Incorrect sparse morph import or instance weights: ${report}")
endif()
file(WRITE "${project}/Art/Impact.wav" "bad WAV")
run(1 Test.fndoc)
file(COPY_FILE "${CMAKE_CURRENT_LIST_DIR}/../Manual/Examples/Marble/Assets/Audio/Impact.wav" "${project}/Art/Impact.wav")
file(WRITE "${project}/Art/Controller.lua" "return {")
run(1 Test.fndoc)
run(1 missing.fndoc)
run(2)
file(REMOVE_RECURSE "${project}")
