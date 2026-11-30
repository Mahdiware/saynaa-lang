/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_optionals.h"
#include "net/saynaa_net.h"

// Standard libraries.
void registerModuleMath(VM* vm);
void registerModuleTypes(VM* vm);
void registerModuleTime(VM* vm);
void registerModuleIO(VM* vm);
void registerModulePath(VM* vm);
void registerModuleOS(VM* vm);
void registerModuleJson(VM* vm);
void registerModuleDummy(VM* vm);
void registerModuleTerm(VM* vm);
void registerModuleRegex(VM* vm);
void registerModuleCompile(VM* vm);
void registerModuleDebug(VM* vm);
void registerModuleZip(VM* vm);

// Native networking modules.
void registerModuleSocket(VM* vm);
void registerModuleHttp(VM* vm);
void registerModuleSsl(VM* vm);
void registerModuleAsyncio(VM* vm);
void registerModuleDns(VM* vm);

void cleanupModuleTerm(VM* vm);

// Registers the modules.
void registerLibs(VM* vm) {
  // On Windows every networking module depends on Winsock being initialized.
  netInitPlatform();

  registerModuleMath(vm);
  registerModuleTypes(vm);
  registerModuleTime(vm);
  registerModuleIO(vm);
  registerModulePath(vm);
  registerModuleOS(vm);
  registerModuleJson(vm);
  registerModuleDummy(vm);
  registerModuleTerm(vm);
  registerModuleCompile(vm);
  registerModuleDebug(vm);
  registerModuleRegex(vm);
  registerModuleZip(vm);

  registerModuleSocket(vm);
  registerModuleHttp(vm);
  registerModuleSsl(vm);
  registerModuleAsyncio(vm);
  registerModuleDns(vm);
}

// Cleanup the modules.
void cleanupLibs(VM* vm) {
  cleanupModuleTerm(vm);
}