// (2026-12-24) GDK_LOCAL_SAVES=1: the rest of the XGameSave calls on the offline user's local provider, over local_save_store.h: containers, blobs, updates, quota, and their
// asynchronous forms through the runtime's own XAsync. Slots as in Microsoft's gdk_slot_map.json, meanings and layouts as in XGameSave.h. exec297: the title asks for container
// information at its start and for a container (slot 16) as the story begins; refused, it kept neither settings nor progress. Included by loader_interposers.cpp.
bool local_saves_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_LOCAL_SAVES"); return v && *v == '1'; }();
  return on;
}
struct LocalSaveContainer { std::wstring store, folder; std::string name; };                          // XGameSaveContainerHandle
struct LocalSaveUpdate { std::wstring store, folder; std::string name, display; saves::Update ops; };  // XGameSaveUpdateHandle
std::map<uint64_t, std::shared_ptr<LocalSaveContainer>> g_save_containers;  // (g_save_lock) live handles, all three
std::map<uint64_t, std::shared_ptr<LocalSaveUpdate>> g_save_updates;
struct SaveOutcome { HRESULT hr = E_PENDING; size_t bytes = 0; uint32_t count = 0; };
std::map<uint64_t, std::shared_ptr<SaveOutcome>> g_save_outcomes;  // by the caller's XAsyncBlock, until its result is taken
struct SaveOp {
  std::shared_ptr<SaveOutcome> out = std::make_shared<SaveOutcome>();
  std::function<HRESULT(SaveOutcome&)> work;
  std::function<HRESULT(void*, size_t)> fill;  // the result into the caller's buffer
};
const char kSaveOpIdentity = 0;
HRESULT CALLBACK save_op(uint32_t op, const XAsyncProviderData* data) {
  auto* st = static_cast<SaveOp*>(data->context);
  switch (op) {
    case kOpBegin: {
      auto schedule = xasync_slot<HRESULT(WINAPI*)(void*, void*, uint32_t)>(9);
      return schedule ? schedule(g_xasync_real.load(), data->async, 0) : E_FAIL;
    }
    case kOpDoWork: {
      const std::shared_ptr<SaveOutcome> out = st->out;
      out->hr = st->work(*out);
      if (auto complete = xasync_slot<void(WINAPI*)(void*, void*, HRESULT, size_t)>(10)) complete(g_xasync_real.load(), data->async, out->hr, SUCCEEDED(out->hr) ? out->bytes : 0);
      return S_OK;
    }
    case kOpGetResult: return st->fill ? st->fill(data->buffer, data->bufferSize) : S_OK;
    case kOpCleanup: delete st; return S_OK;
    default: return S_OK;
  }
}
HRESULT begin_save_op(uint64_t async, std::function<HRESULT(SaveOutcome&)> work, std::function<HRESULT(void*, size_t)> fill = {}) {
  auto begin = xasync_slot<HRESULT(WINAPI*)(void*, void*, void*, const void*, const char*, void*)>(7);
  if (!begin || !async) return E_NOTIMPL;
  auto* st = new SaveOp;
  st->work = std::move(work), st->fill = std::move(fill);
  {
    std::lock_guard g(g_save_lock);
    g_save_outcomes[async] = st->out;
  }
  const HRESULT hr = begin(g_xasync_real.load(), reinterpret_cast<void*>(async), st, &kSaveOpIdentity, "gdkcompat local XGameSave", reinterpret_cast<void*>(&save_op));
  if (FAILED(hr)) {
    std::lock_guard g(g_save_lock);
    g_save_outcomes.erase(async);
    delete st;
  }
  return hr;
}
// The result of such an operation; `count`: what its work counted.
HRESULT save_op_result(uint64_t async, size_t bytes, void* buffer, uint32_t* count = nullptr) {
  std::shared_ptr<SaveOutcome> out;
  {
    std::lock_guard g(g_save_lock);
    if (const auto it = g_save_outcomes.find(async); it != g_save_outcomes.end()) out = it->second;
  }
  if (!out) return E_INVALIDARG;
  if (out->hr == E_PENDING) return E_PENDING;
  HRESULT hr = out->hr;
  if (SUCCEEDED(hr) && out->bytes) {
    auto result = xasync_slot<HRESULT(WINAPI*)(void*, void*, const void*, size_t, void*, size_t*)>(11);
    size_t used = 0;
    hr = result ? result(g_xasync_real.load(), reinterpret_cast<void*>(async), &kSaveOpIdentity, bytes, buffer, &used) : E_NOTIMPL;
  }
  if (count) *count = SUCCEEDED(hr) ? out->count : 0;
  if (hr != HRESULT(saves::kSmallBuffer)) {
    std::lock_guard g(g_save_lock);
    g_save_outcomes.erase(async);
  }
  return hr;
}
std::string save_name(uint64_t p, size_t most) {
  const char* s = reinterpret_cast<const char*>(p);
  return s ? std::string(s, strnlen(s, most + 1)) : std::string();
}
HRESULT commit_save(const LocalSaveUpdate& u) {
  uint64_t bytes = 0;
  for (const auto& [n, d] : u.ops) bytes += d ? d->size() : 0;
  if (bytes > saves::kMostUpdate) return HRESULT(saves::kTooBig);
  static std::mutex one;  // one at a time: the title may send several
  std::lock_guard g(one);
  if (saves::used(u.store) + bytes > saves::kQuota) return HRESULT(saves::kOverQuota);
  const uint32_t r = saves::commit(u.folder, u.ops);
  log::info("local saves: container \"{}\" (\"{}\"): {} blob(s), {} bytes -> 0x{:08x}", u.name, u.display, u.ops.size(), bytes, r);
  return HRESULT(r);
}
// Slots 6..12 and 16..29; true: answered (r set).
bool local_save_call(int N, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t& r) {
  if (!local_saves_on() || N < 6 || N > 29 || (N >= 13 && N <= 15)) return false;
  std::wstring store;
  std::shared_ptr<LocalSaveContainer> box;
  std::shared_ptr<LocalSaveUpdate> update;
  bool result = false;
  {
    std::lock_guard g(g_save_lock);
    if (g_save_providers.count(a)) store = reinterpret_cast<LocalSaveProvider*>(a)->folder;
    if (const auto it = g_save_containers.find(a); it != g_save_containers.end()) box = it->second;
    if (const auto it = g_save_updates.find(a); it != g_save_updates.end()) update = it->second;
    result = g_save_outcomes.count(a) != 0;
  }
  const auto done = [&](HRESULT hr) { r = uint64_t(uint32_t(hr)); };
  const auto remains = [](const std::wstring& s) { return int64_t(saves::kQuota - std::min(saves::kQuota, saves::used(s))); };
  const auto remove = [](const std::wstring& s, const std::string& name) {
    std::error_code ec;
    if (name.empty() || name.size() > 256) return HRESULT(saves::kBadName);
    std::filesystem::remove_all(std::filesystem::path(s) / saves::file_of(name), ec);
    log::info("local saves: container \"{}\" deleted by the title -> {}", name, ec ? ec.message() : "ok");
    return ec ? E_FAIL : S_OK;
  };
  const auto pick = [](uint64_t names, uint32_t n) {
    std::optional<std::vector<std::string>> of;
    if (names) for (of.emplace(); n--; names += 8) of->push_back(save_name(*reinterpret_cast<const uint64_t*>(names), 64));
    return of;
  };
  bool ours = true;
  if (N == 6 && !store.empty()) {  // CloseProvider
    std::lock_guard g(g_save_lock);
    g_save_providers.erase(a);
    delete reinterpret_cast<LocalSaveProvider*>(a);
    done(S_OK);
  } else if (N == 7 && !store.empty() && b) *reinterpret_cast<int64_t*>(b) = remains(store), done(S_OK);
  else if (N == 8 && !store.empty()) {
    auto left = std::make_shared<int64_t>(0);
    done(begin_save_op(b, [=](SaveOutcome& o) { return *left = remains(store), o.bytes = 8, S_OK; },
                       [left](void* to, size_t n) { return n < 8 || !to ? E_INVALIDARG : (std::memcpy(to, left.get(), 8), S_OK); }));
  } else if (N == 9 && result) done(save_op_result(a, 8, reinterpret_cast<void*>(b)));
  else if (N == 10 && !store.empty()) done(remove(store, save_name(b, 256)));
  else if (N == 11 && !store.empty()) done(begin_save_op(c, [=, name = save_name(b, 256)](SaveOutcome&) { return remove(store, name); }));
  else if ((N == 12 || N == 29) && result) done(save_op_result(a, 0, nullptr));
  else if (N == 16 && !store.empty() && c) {  // CreateContainer(provider, name, XGameSaveContainerHandle*): the folder comes with the first update
    const std::string name = save_name(b, 256);
    *reinterpret_cast<uint64_t*>(c) = 0;
    if (name.empty() || name.size() > 256) return done(HRESULT(saves::kBadName)), true;
    auto made = std::make_shared<LocalSaveContainer>(LocalSaveContainer{store, store + L"\\" + saves::file_of(name), name});
    saves::settle(made->folder);
    std::lock_guard g(g_save_lock);
    *reinterpret_cast<uint64_t*>(c) = uint64_t(made.get()), g_save_containers[uint64_t(made.get())] = made;
    done(S_OK);
  } else if (N == 17 && box) {
    std::lock_guard g(g_save_lock);
    g_save_containers.erase(a), done(S_OK);
  } else if ((N == 18 || N == 19) && box) {  // EnumerateBlobInfo(container, context, callback), ...ByName(container, prefix, context, callback)
    struct Info { const char* name; uint32_t size; };
    auto each = reinterpret_cast<bool(CALLBACK*)(const Info*, void*)>(N == 18 ? c : d);
    for (const auto& blob : saves::blobs(box->folder, N == 19 ? save_name(b, 64) : std::string())) {
      const Info info{blob.name.c_str(), uint32_t(blob.size)};
      if (!each || !each(&info, reinterpret_cast<void*>(N == 18 ? b : c))) break;
    }
    done(S_OK);
  } else if (N == 20 && box && c) {  // ReadBlobData(container, names, countOfBlobs*, blobsSize, blobData)
    std::vector<saves::Blob> list;
    size_t need = 0;
    uint32_t hr = saves::select(box->folder, pick(b, *reinterpret_cast<uint32_t*>(c)), list, need);
    if (!hr) hr = saves::read_into(box->folder, list, reinterpret_cast<void*>(e), size_t(d));
    if (!hr) *reinterpret_cast<uint32_t*>(c) = uint32_t(list.size());
    done(HRESULT(hr));
  } else if (N == 21 && box) {  // ReadBlobDataAsync(container, names, countOfBlobs, async)
    auto list = std::make_shared<std::vector<saves::Blob>>();
    done(begin_save_op(d, [box, list, names = pick(b, uint32_t(c))](SaveOutcome& o) {
           const uint32_t hr = saves::select(box->folder, names, *list, o.bytes);
           return o.count = uint32_t(list->size()), HRESULT(hr);
         }, [box, list](void* to, size_t n) { return HRESULT(saves::read_into(box->folder, *list, to, n)); }));
  } else if (N == 22 && result) done(save_op_result(a, size_t(b), reinterpret_cast<void*>(c), reinterpret_cast<uint32_t*>(d)));
  else if (N == 23 && box && c) {  // CreateUpdate(container, displayName, XGameSaveUpdateHandle*)
    auto made = std::make_shared<LocalSaveUpdate>(LocalSaveUpdate{box->store, box->folder, box->name, save_name(b, 127), {}});
    std::lock_guard g(g_save_lock);
    *reinterpret_cast<uint64_t*>(c) = uint64_t(made.get()), g_save_updates[uint64_t(made.get())] = made;
    done(S_OK);
  } else if (N == 24 && update) {
    std::lock_guard g(g_save_lock);
    g_save_updates.erase(a), done(S_OK);
  } else if ((N == 25 || N == 26) && update) {  // SubmitBlobWrite(update, name, data, bytes), SubmitBlobDelete(update, name)
    const std::string name = save_name(b, 64);
    if (name.empty() || name.size() > 64 || (N == 25 && d && !c)) return done(E_INVALIDARG), true;
    if (N == 25 && d > saves::kMostUpdate) return done(HRESULT(saves::kTooBig)), true;
    if (N == 25) update->ops[name] = std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(c), reinterpret_cast<const uint8_t*>(c) + d);
    else update->ops[name] = std::nullopt;
    done(S_OK);
  } else if (N == 27 && update) done(commit_save(*update));
  else if (N == 28 && update) done(begin_save_op(b, [now = *update](SaveOutcome&) { return commit_save(now); }));
  else ours = false;
  if (!ours) return false;
  static std::atomic<uint32_t> told[32];
  if (const uint32_t n = ++told[N]; n <= 12 || (n & (n - 1)) == 0)
    log::info("local saves: slot {} call #{} (0x{:x}, {}, 0x{:x}, 0x{:x}) -> 0x{:08x}", N, n, a,
              N == 10 || N == 11 || N == 16 || N == 19 || N == 23 || N == 25 || N == 26 ? "\"" + save_name(b, 256) + "\"" : std::format("0x{:x}", b), c, d, uint32_t(r));
  return true;
}
