#!/bin/bash
# patch.sh <aosp dir> : what today's compiler / the branch heads need in the fetched trees (idempotent)
cd "$1" || exit 1
grep -rlE 'sp<[A-Za-z_]+>::make\(' */hardware_interfaces --include='*.cpp' | xargs -r sed -i -E 's/\bsp<([A-Za-z_]+)>::make\(/new \1(/g'
# (this libutils' sp<> has no operator bool)
sed -i -E 's/\bif \((streamOut|streamIn)\) \{/if (\1 != nullptr) {/' */hardware_interfaces/audio/core/all-versions/default/Device.cpp
for f in */system_core/libutils/include/utils/StrongPointer.h; do
  grep -q 'operator bool' $f || sed -i 's/^\( *\)inline T\* *get() const.*$/&\n\1explicit operator bool() const { return m_ptr != nullptr; }/' $f
done
# (15: one declaration of GetSupportedAlgorithms returns const, the implementations AndroidKeymaster3Device.cpp includes do not)
sed -i 's/const keymaster_algorithm_t\* GetSupportedAlgorithms/keymaster_algorithm_t* GetSupportedAlgorithms/' */system_keymaster/include/keymaster/keymaster_context.h */system_keymaster/include/keymaster/contexts/soft_keymaster_context.h
