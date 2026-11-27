#include <hip/hip_runtime.h>

#include <cstdio>

__global__ void increment(int *value) { ++*value; }

int main() {
  int devices = 0;
  auto status = hipGetDeviceCount(&devices);
  if (status != hipSuccess || devices == 0) {
    std::fprintf(stderr, "HIP device discovery failed: %s (devices=%d)\n",
                 hipGetErrorString(status), devices);
    return 1;
  }

  int *device_value = nullptr;
  int value = 41;
  status = hipMalloc(&device_value, sizeof(value));
  if (status == hipSuccess)
    status =
        hipMemcpy(device_value, &value, sizeof(value), hipMemcpyHostToDevice);
  if (status == hipSuccess) {
    increment<<<1, 1>>>(device_value);
    status = hipGetLastError();
  }
  if (status == hipSuccess)
    status = hipDeviceSynchronize();
  if (status == hipSuccess)
    status =
        hipMemcpy(&value, device_value, sizeof(value), hipMemcpyDeviceToHost);
  if (device_value) {
    const auto free_status = hipFree(device_value);
    if (status == hipSuccess)
      status = free_status;
  }
  if (status != hipSuccess || value != 42) {
    std::fprintf(stderr, "HIP kernel smoke test failed: %s (value=%d)\n",
                 hipGetErrorString(status), value);
    return 1;
  }
  std::printf("HIP kernel smoke test passed on %d device(s)\n", devices);
}
