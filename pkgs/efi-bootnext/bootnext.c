#include <efi.h>
#include <efilib.h>

#ifndef TARGET_BOOT_LABEL
#define TARGET_BOOT_LABEL L"NixOS"
#endif

#ifndef TARGET_LOADER_PATH
#define TARGET_LOADER_PATH L"\\EFI\\systemd\\systemd-bootx64.efi"
#endif

// systemd-boot's EFI variable vendor GUID (4a67b082-0a4c-41cf-b6c7-440b29bb8c4f).
static EFI_GUID loader_guid = {
  0x4a67b082, 0x0a4c, 0x41cf, { 0xb6, 0xc7, 0x44, 0x0b, 0x29, 0xbb, 0x8c, 0x4f }
};

// Format "BootXXXX" directly: gnu-efi's SPrint %04X does not zero-pad like
// standard printf (it formats unpadded/variable-width hex).
static void
format_boot_var(CHAR16 out[9], UINT16 id) {
  static const CHAR16 hex[] = L"0123456789ABCDEF";
  out[0] = L'B';
  out[1] = L'o';
  out[2] = L'o';
  out[3] = L't';
  out[4] = hex[(id >> 12) & 0xF];
  out[5] = hex[(id >> 8) & 0xF];
  out[6] = hex[(id >> 4) & 0xF];
  out[7] = hex[id & 0xF];
  out[8] = L'\0';
}

static CHAR16
ascii_lower16(CHAR16 c) {
  if (c >= L'A' && c <= L'Z') {
    return (CHAR16)(c + (L'a' - L'A'));
  }
  return c;
}

static BOOLEAN
str_eq_ci16(const CHAR16 *a, const CHAR16 *b) {
  while (*a && *b) {
    if (ascii_lower16(*a) != ascii_lower16(*b)) {
      return FALSE;
    }
    a++;
    b++;
  }
  return *a == L'\0' && *b == L'\0';
}

static UINT8 *
read_efi_var(CHAR16 *name, EFI_GUID *guid, UINTN *out_size) {
  UINTN size = 0;
  UINT32 attr = 0;
  EFI_STATUS status = uefi_call_wrapper(RT->GetVariable, 5, name, guid, &attr, &size, NULL);
  if (status != EFI_BUFFER_TOO_SMALL || size == 0) {
    return NULL;
  }

  UINT8 *buf = AllocatePool(size);
  if (!buf) {
    return NULL;
  }

  status = uefi_call_wrapper(RT->GetVariable, 5, name, guid, &attr, &size, buf);
  if (EFI_ERROR(status)) {
    FreePool(buf);
    return NULL;
  }

  *out_size = size;
  return buf;
}

static BOOLEAN
filepath_matches_loader(const UINT8 *fp_data, UINTN fp_len, const CHAR16 *want_path) {
  UINTN off = 0;
  while (off + 4 <= fp_len) {
    const EFI_DEVICE_PATH *node = (const EFI_DEVICE_PATH *)(fp_data + off);
    UINTN node_len = (UINTN)node->Length[0] | ((UINTN)node->Length[1] << 8);
    if (node_len < 4 || off + node_len > fp_len) {
      break;
    }
    if (DevicePathType(node) == END_DEVICE_PATH_TYPE) {
      break;
    }
    if (DevicePathType(node) == MEDIA_DEVICE_PATH &&
        DevicePathSubType(node) == MEDIA_FILEPATH_DP &&
        node_len > 4) {
      const CHAR16 *path = (const CHAR16 *)(fp_data + off + 4);
      UINTN max_chars = (node_len - 4) / sizeof(CHAR16);
      BOOLEAN terminated = FALSE;
      for (UINTN i = 0; i < max_chars; i++) {
        if (path[i] == L'\0') {
          terminated = TRUE;
          break;
        }
      }
      if (terminated) {
        if (str_eq_ci16(path, want_path)) {
          return TRUE;
        }
        // Also accept without leading backslash if firmware stripped it.
        if (want_path[0] == L'\\' && str_eq_ci16(path, want_path + 1)) {
          return TRUE;
        }
      }
    }
    off += node_len;
  }
  return FALSE;
}

static BOOLEAN
boot_option_matches(UINT16 boot_num, const CHAR16 *want_label, const CHAR16 *want_loader) {
  CHAR16 var_name[9];
  format_boot_var(var_name, boot_num);

  UINTN size = 0;
  UINT8 *data = read_efi_var(var_name, &EfiGlobalVariable, &size);
  if (!data) {
    return FALSE;
  }

  // EFI_LOAD_OPTION: UINT32 Attributes (4) + UINT16 FilePathListLength (2)
  //                + CHAR16 Description[] (NUL-terminated) + FilePathList[]
  BOOLEAN match = FALSE;
  if (size >= 8) {
    UINT16 fp_len = (UINT16)data[4] | ((UINT16)data[5] << 8);
    const CHAR16 *desc = (const CHAR16 *)(data + 6);
    UINTN max_chars = (size - 6) / sizeof(CHAR16);
    UINTN desc_len = 0;
    BOOLEAN terminated = FALSE;
    for (UINTN i = 0; i < max_chars; i++) {
      if (desc[i] == L'\0') {
        desc_len = i;
        terminated = TRUE;
        break;
      }
    }
    if (terminated) {
      UINTN fp_off = 6 + (desc_len + 1) * sizeof(CHAR16);
      BOOLEAN loader_ok = (fp_len > 0 && fp_off + fp_len <= size &&
                           filepath_matches_loader(data + fp_off, fp_len, want_loader));
      BOOLEAN label_ok = str_eq_ci16(desc, want_label);
      if (loader_ok || label_ok) {
        match = TRUE;
      }
    }
  }

  FreePool(data);
  return match;
}

static BOOLEAN
find_target_boot_num(const CHAR16 *want_label, const CHAR16 *want_loader, UINT16 *out_num) {
  UINTN order_size = 0;
  UINT16 *order = (UINT16 *)read_efi_var(L"BootOrder", &EfiGlobalVariable, &order_size);
  if (order) {
    UINTN count = order_size / sizeof(UINT16);
    for (UINTN i = 0; i < count; i++) {
      if (boot_option_matches(order[i], want_label, want_loader)) {
        *out_num = order[i];
        FreePool(order);
        return TRUE;
      }
    }
    FreePool(order);
  }

  // Fallback: scan Boot0000..Boot007F in case firmware omitted it from BootOrder.
  for (UINT16 id = 0; id < 0x0080; id++) {
    if (boot_option_matches(id, want_label, want_loader)) {
      *out_num = id;
      return TRUE;
    }
  }

  return FALSE;
}

static void
maybe_set_oneshot_entry(EFI_HANDLE ImageHandle) {
  EFI_LOADED_IMAGE *loaded = NULL;
  EFI_STATUS status = uefi_call_wrapper(
      BS->HandleProtocol, 3, ImageHandle, &LoadedImageProtocol, (VOID **)&loaded);
  if (EFI_ERROR(status) || !loaded || !loaded->LoadOptions || loaded->LoadOptionsSize < sizeof(CHAR16)) {
    return;
  }

  // Extract the last whitespace-delimited token ending in ".conf".
  CHAR16 *raw = (CHAR16 *)loaded->LoadOptions;
  UINTN max_chars = loaded->LoadOptionsSize / sizeof(CHAR16);
  UINTN len = 0;
  while (len < max_chars && raw[len] != L'\0') {
    len++;
  }
  while (len > 0 && (raw[len - 1] == L' ' || raw[len - 1] == L'\t' || raw[len - 1] == L'\r' || raw[len - 1] == L'\n')) {
    len--;
  }
  if (len == 0) {
    return;
  }

  UINTN start = len;
  while (start > 0 && raw[start - 1] != L' ' && raw[start - 1] != L'\t') {
    start--;
  }
  UINTN tok_len = len - start;
  if (tok_len < 6 || tok_len >= 127) {
    return;
  }

  CHAR16 entry[128];
  for (UINTN i = 0; i < tok_len; i++) {
    entry[i] = raw[start + i];
  }
  entry[tok_len] = L'\0';

  if (StrCmp(entry + tok_len - 5, L".conf") != 0) {
    return;
  }

  uefi_call_wrapper(
      RT->SetVariable,
      5,
      L"LoaderEntryOneShot",
      &loader_guid,
      EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
      (tok_len + 1) * sizeof(CHAR16),
      entry);
}

EFI_STATUS EFIAPI
efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
  InitializeLib(ImageHandle, SystemTable);

  UINT16 target_num = 0;
  if (!find_target_boot_num(TARGET_BOOT_LABEL, TARGET_LOADER_PATH, &target_num)) {
    Print(L"efi-bootnext: UEFI boot entry '%s' (%s) not found\n",
          TARGET_BOOT_LABEL, TARGET_LOADER_PATH);
    uefi_call_wrapper(BS->Stall, 1, 5000000);
    return EFI_NOT_FOUND;
  }

  maybe_set_oneshot_entry(ImageHandle);

  EFI_STATUS status = uefi_call_wrapper(
      RT->SetVariable,
      5,
      L"BootNext",
      &EfiGlobalVariable,
      EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
      sizeof(UINT16),
      &target_num);
  if (EFI_ERROR(status)) {
    CHAR16 var_name[9];
    format_boot_var(var_name, target_num);
    Print(L"efi-bootnext: failed to set BootNext=%s (%r)\n", var_name, status);
    uefi_call_wrapper(BS->Stall, 1, 5000000);
    return status;
  }

  uefi_call_wrapper(RT->ResetSystem, 4, EfiResetWarm, EFI_SUCCESS, 0, NULL);
  uefi_call_wrapper(RT->ResetSystem, 4, EfiResetCold, EFI_SUCCESS, 0, NULL);
  return EFI_DEVICE_ERROR;
}
