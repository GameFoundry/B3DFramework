#!/bin/bash

# -----------------------------------------------
# Banshee 3D Engine
# Copyright (c) 2025 Marko Pintera. All rights reserved.
# -----------------------------------------------
#
# B3DUploadBinaries.sh - Package and upload dependencies and data
#
# Usage:
#   ./B3DUploadBinaries.sh <package-name> [options]
#
# Options:
#   --backend <name>  Upload backend: 'rclone' (Cloudflare R2) or 'ftp'; defaults to
#                     B3D_UPLOAD_BACKEND from the credentials file or environment, else 'rclone'
#   --no-upload       Create archive but skip upload
#   --no-bump         Re-upload current version without incrementing it
#   --dry-run         Print actions without executing
#   --credentials     Path to credentials file
#   --platform <name> Platform the package belongs to (Win32/MacOS/Linux/PS5/...) instead of the host.
#                     Names the archive suffix, locates the package in the platform overlay's
#                     Dependencies folder when the overlay has one, and selects the platform's
#                     upload location from the credentials file (see below)
#   --folder <path>   Package folder to archive, for dependencies outside the Dependencies folders
#   --output <dir>    Copy the created archive into this folder (implies --no-upload)
#   --archive <path>  Upload an already prepared archive instead of packaging a folder; the
#                     archive's name carries its platform, which selects the upload location
#                     (with --exists only the file name matters; the file need not exist locally)
#   --version <n>     Package version to use instead of the folder's .reqversion (implies --no-bump)
#   --exists          Report whether the package version is on the server: exit 0 present, 3 absent, 1 error
#   --if-missing      Upload only when the archive is absent from the server (never overwrites)
#   --list            List available packages
#   --check-outdated  Check which packages need to be re-uploaded (slow)
#   --help            Show help message
#
# Credentials file format (auto-detected):
#   - key=value lines (preferred): both backends in one file, e.g.
#       B3D_UPLOAD_BACKEND=rclone
#       B3D_FTP_URL=ftp://example.com
#       B3D_R2_ACCOUNT_ID=...
#     A key suffixed with a platform name in upper case (e.g. B3D_R2_BUCKET_PS5) applies to that
#     platform's packages only and overrides the plain key for them. This routes a platform
#     overlay's packages to a location of their own, which must be the one the overlay's
#     Platform.cmake downloads from (see Framework/Platform/README.md). Unsuffixed keys fill in
#     whatever the platform does not override, so a platform may share the account and
#     credentials and change only the bucket, or use another backend entirely.
#   - Legacy 3-line FTP format (URL / user / pass) is still accepted.
#
# Environment variables (checked if not in credentials file; the platform suffix applies to them too):
#   B3D_UPLOAD_BACKEND         Backend used when --backend is not given
#   FTP backend:
#     B3D_FTP_URL              FTP server URL
#     B3D_FTP_USER             FTP username
#     B3D_FTP_PASS             FTP password
#   rclone/R2 backend:
#     B3D_R2_ACCOUNT_ID        Cloudflare account ID
#     B3D_R2_ACCESS_KEY_ID     R2 access key ID
#     B3D_R2_SECRET_ACCESS_KEY R2 secret access key
#     B3D_R2_BUCKET            Target bucket name
#     B3D_R2_PATH              Optional prefix inside the bucket
#     B3D_R2_PUBLIC_URL        Optional public URL printed after upload

# Script directory
ScriptDir="$(cd "$(dirname "${BASH_SOURCE[0]}")" &> /dev/null && pwd)"
FrameworkDir="$(cd "$ScriptDir/.." &> /dev/null && pwd)"
RootDir="$(cd "$FrameworkDir/.." &> /dev/null && pwd)"

# Platform detection
Platform="$OSTYPE"

# Newer versions of Git for Windows report "cygwin" instead of "msys"
if [[ $Platform == "cygwin" ]]; then
	Platform="win32"
fi

# Default options
Backend=""
NoUpload=false
NoBump=false
DryRun=false
CredentialsFile=""
ListPackages=false
CheckOutdated=false
PackageName=""
PlatformOverride=""
FolderOverride=""
OutputFolder=""
PreparedArchive=""
VersionOverride=""
CheckExists=false
IfMissing=false

# Credentials (populated by load_credentials)
CredentialKeys=(
	B3D_UPLOAD_BACKEND
	B3D_FTP_URL B3D_FTP_USER B3D_FTP_PASS
	B3D_R2_ACCOUNT_ID B3D_R2_ACCESS_KEY_ID B3D_R2_SECRET_ACCESS_KEY B3D_R2_BUCKET B3D_R2_PATH B3D_R2_PUBLIC_URL
)
for credentialKey in "${CredentialKeys[@]}"; do
	printf -v "$credentialKey" '%s' "${!credentialKey:-}"
done

# Platform the package being handled belongs to, or empty for a platform-independent package (data packages).
# Its upper-case form suffixes the credential keys that apply to it alone.
PackagePlatform=""

# -----------------------------------------------
# Usage/Help
# -----------------------------------------------
show_usage() {
	echo "B3DUploadBinaries - Package and upload dependencies and data"
	echo ""
	echo "Usage: $0 <package-name> [options]"
	echo ""
	echo "Options:"
	echo "  --backend <name>  Upload backend: 'rclone' (R2) or 'ftp'; default from B3D_UPLOAD_BACKEND, else rclone"
	echo "  --no-upload       Create archive but skip upload"
	echo "  --no-bump         Re-upload current version without incrementing it"
	echo "  --dry-run         Print actions without executing"
	echo "  --credentials     Path to credentials file"
	echo "  --platform <name> Platform the package belongs to (Win32/MacOS/Linux/PS5/...) instead of the host."
	echo "                    Names the archive suffix, locates the package in the platform overlay's"
	echo "                    Dependencies folder when the overlay has one, and selects the platform's"
	echo "                    upload location from the credentials file"
	echo "  --folder <path>   Package folder to archive, for dependencies outside the Dependencies folders"
	echo "  --output <dir>    Copy the created archive into this folder (implies --no-upload)"
	echo "  --archive <path>  Upload an already prepared archive instead of packaging a folder; the archive's"
	echo "                    name carries its platform, which selects the upload location"
	echo "                    (with --exists only the file name matters; the file need not exist locally)"
	echo "  --version <n>     Package version to use instead of the folder's .reqversion (implies --no-bump)"
	echo "  --exists          Report whether the package version is on the server: exit 0 present, 3 absent, 1 error"
	echo "  --if-missing      Upload only when the archive is absent from the server (never overwrites)"
	echo "  --list            List available packages"
	echo "  --check-outdated  Check which packages need to be re-uploaded (slow)"
	echo "  --help            Show this help message"
	echo ""
	echo "Credentials file format:"
	echo "  - key=value lines (preferred); recognized keys are the env vars below"
	echo "  - A key suffixed with a platform name in upper case (e.g. B3D_R2_BUCKET_PS5) applies to that"
	echo "    platform's packages only and overrides the plain key for them; plain keys fill in the rest"
	echo "  - Legacy 3-line FTP format (URL / user / pass) is still accepted"
	echo ""
	echo "Environment variables (checked if not in credentials file; the platform suffix applies too):"
	echo "  FTP backend:"
	echo "    B3D_FTP_URL              FTP server URL"
	echo "    B3D_FTP_USER             FTP username"
	echo "    B3D_FTP_PASS             FTP password"
	echo "  rclone/R2 backend:"
	echo "    B3D_R2_ACCOUNT_ID        Cloudflare account ID"
	echo "    B3D_R2_ACCESS_KEY_ID     R2 access key ID"
	echo "    B3D_R2_SECRET_ACCESS_KEY R2 secret access key"
	echo "    B3D_R2_BUCKET            Target bucket name"
	echo "    B3D_R2_PATH              Optional prefix inside the bucket"
	echo "    B3D_R2_PUBLIC_URL        Optional public URL printed after upload"
	echo "    B3D_UPLOAD_BACKEND       Backend used when --backend is not given"
	echo ""
	echo "Examples:"
	echo "  $0 --list                              # List all available packages"
	echo "  $0 XShaderCompiler                     # Upload dependency to R2"
	echo "  $0 FrameworkData --backend ftp         # Upload via FTP instead"
	echo "  $0 XShaderCompiler --no-upload         # Create archive only"
	echo "  $0 XShaderCompiler --no-bump           # Re-upload current version"
	echo "  $0 XShaderCompiler --exists            # Is the required version on the server?"
	echo "  $0 snappy --platform PS5               # Upload the PS5 overlay's snappy to the PS5 location"
	echo "  $0 --archive XShaderCompiler_Win32_12.tar.gz --if-missing   # Publish a prepared archive"
}

# -----------------------------------------------
# Check if package is outdated
# Returns 0 if outdated, 1 if up-to-date
# -----------------------------------------------
is_package_outdated() {
	local packageDir="$1"
	local versionFile="$packageDir/.version"

	# No .version file means outdated
	if [ ! -f "$versionFile" ]; then
		return 0
	fi

	# Get .version file timestamp (seconds since epoch)
	local versionTime
	versionTime=$(stat -c %Y "$versionFile" 2>/dev/null || stat -f %m "$versionFile" 2>/dev/null)

	# Check if any file is newer than .version by more than 60 seconds
	while IFS= read -r -d '' file; do
		# Skip hidden files and the version file itself
		local basename
		basename=$(basename "$file")
		if [[ "$basename" == .* ]]; then
			continue
		fi

		local fileTime
		fileTime=$(stat -c %Y "$file" 2>/dev/null || stat -f %m "$file" 2>/dev/null)

		# If file is more than 60 seconds newer than .version
		if [ $((fileTime - versionTime)) -gt 60 ]; then
			return 0
		fi
	done < <(find "$packageDir" -type f -print0)

	return 1
}

# Prints the platform name a package folder under Framework/Platform/<name>/Dependencies/ belongs to.
overlay_platform_name() {
	local dependenciesDir
	dependenciesDir=$(dirname "${1%/}")
	basename "$(dirname "$dependenciesDir")"
}

# -----------------------------------------------
# List Available Packages
# -----------------------------------------------
list_packages() {
	echo "Available packages:"
	echo ""
	echo "=== Dependency Packages (platform-specific) ==="

	# List all directories in Dependencies folder
	if [ -d "$FrameworkDir/Dependencies" ]; then
		for dir in "$FrameworkDir/Dependencies"/*/; do
			if [ -d "$dir" ]; then
				name=$(basename "$dir")
				# Skip hidden directories
				if [[ "$name" != .* ]]; then
					echo "  $name"
				fi
			fi
		done
	else
		echo "  (No dependencies folder found)"
	fi

	echo ""
	echo "=== Platform Overlay Dependency Packages (pass --platform <name>) ==="
	local foundOverlayPackage=false
	for dir in "$FrameworkDir"/Platform/*/Dependencies/*/; do
		[ -d "$dir" ] || continue
		name=$(basename "$dir")
		if [[ "$name" != .* ]]; then
			printf "  %-8s %s\n" "$(overlay_platform_name "$dir")" "$name"
			foundOverlayPackage=true
		fi
	done
	if [ "$foundOverlayPackage" = false ]; then
		echo "  (none)"
	fi

	echo ""
	echo "=== Data Packages (platform-independent) ==="
	printf "  %-22s -> %s\n" "FrameworkData" "Framework/Data/"
	printf "  %-22s -> %s\n" "FrameworkDataRaw" "Framework/Data/Raw/"
	printf "  %-22s -> %s\n" "FrameworkDocumentation" "Framework/Documentation/"
	printf "  %-22s -> %s\n" "ExampleData" "Framework/Examples/Data/"
	printf "  %-22s -> %s\n" "EditorData" "Data/"
	printf "  %-22s -> %s\n" "EditorDataRaw" "Data/Raw/"
}

# -----------------------------------------------
# Check Outdated Packages
# -----------------------------------------------
check_outdated() {
	echo "Checking for outdated packages (this may take a while)..."
	echo ""

	local foundOutdated=false

	echo "=== Dependency Packages ==="
	if [ -d "$FrameworkDir/Dependencies" ]; then
		# First pass: find longest name for alignment
		local maxLen=0
		for dir in "$FrameworkDir/Dependencies"/*/; do
			if [ -d "$dir" ]; then
				name=$(basename "$dir")
				if [[ "$name" != .* ]] && [ ${#name} -gt $maxLen ]; then
					maxLen=${#name}
				fi
			fi
		done

		# Second pass: check and print outdated
		for dir in "$FrameworkDir/Dependencies"/*/; do
			if [ -d "$dir" ]; then
				name=$(basename "$dir")
				if [[ "$name" != .* ]]; then
					if is_package_outdated "$dir"; then
						printf "  %-${maxLen}s  [OUTDATED]\n" "$name"
						foundOutdated=true
					fi
				fi
			fi
		done
	fi

	echo ""
	echo "=== Platform Overlay Dependency Packages ==="
	for dir in "$FrameworkDir"/Platform/*/Dependencies/*/; do
		[ -d "$dir" ] || continue
		name=$(basename "$dir")
		if [[ "$name" != .* ]] && is_package_outdated "$dir"; then
			printf "  %-8s %-22s  [OUTDATED]\n" "$(overlay_platform_name "$dir")" "$name"
			foundOutdated=true
		fi
	done

	echo ""
	echo "=== Data Packages ==="
	if is_package_outdated "$FrameworkDir/Data"; then
		printf "  %-22s  [OUTDATED]\n" "FrameworkData"
		foundOutdated=true
	fi
	if is_package_outdated "$FrameworkDir/Data/Raw"; then
		printf "  %-22s  [OUTDATED]\n" "FrameworkDataRaw"
		foundOutdated=true
	fi
	if is_package_outdated "$FrameworkDir/Documentation"; then
		printf "  %-22s  [OUTDATED]\n" "FrameworkDocumentation"
		foundOutdated=true
	fi
	if is_package_outdated "$FrameworkDir/Examples/Data"; then
		printf "  %-22s  [OUTDATED]\n" "ExampleData"
		foundOutdated=true
	fi
	if is_package_outdated "$RootDir/Data"; then
		printf "  %-22s  [OUTDATED]\n" "EditorData"
		foundOutdated=true
	fi
	if is_package_outdated "$RootDir/Data/Raw"; then
		printf "  %-22s  [OUTDATED]\n" "EditorDataRaw"
		foundOutdated=true
	fi

	echo ""
	if [ "$foundOutdated" = false ]; then
		echo "All packages are up to date."
	fi
}

# -----------------------------------------------
# Credentials Loading
#
# Reads credentials from a key=value file and settles the B3D_FTP_* / B3D_R2_*
# shell variables. For a package that belongs to a platform, a key suffixed
# with the platform's name in upper case (e.g. B3D_R2_BUCKET_PS5) overrides the
# plain key, so the platform's packages can go to a location of their own.
# Within each, real environment variables take precedence over the file.
#
# A credentials file with no '=' on its first non-comment line is treated as
# the legacy 3-line FTP format (URL / user / pass) for backward compatibility.
# -----------------------------------------------

# Entries of a key=value credentials file, as parallel arrays (populated by load_credentials_file)
CredentialFileKeys=()
CredentialFileValues=()

load_credentials_file() {
	local credFile="$1"
	local line key value firstContent=""

	# Strip CR and find the first non-blank, non-comment line to detect format
	while IFS= read -r line || [ -n "$line" ]; do
		line="${line%$'\r'}"
		[[ -z "$line" ]] && continue
		[[ "$line" == \#* ]] && continue
		firstContent="$line"
		break
	done < "$credFile"

	if [[ "$firstContent" != *"="* ]]; then
		# Legacy 3-line FTP format
		local creds=()
		while IFS= read -r line || [ -n "$line" ]; do
			creds+=("${line%$'\r'}")
		done < "$credFile"
		[ -z "$B3D_FTP_URL" ]  && B3D_FTP_URL="${creds[0]:-}"
		[ -z "$B3D_FTP_USER" ] && B3D_FTP_USER="${creds[1]:-}"
		[ -z "$B3D_FTP_PASS" ] && B3D_FTP_PASS="${creds[2]:-}"
		return
	fi

	# key=value format
	while IFS= read -r line || [ -n "$line" ]; do
		line="${line%$'\r'}"
		[[ -z "$line" ]] && continue
		[[ "$line" == \#* ]] && continue
		[[ "$line" != *"="* ]] && continue

		key="${line%%=*}"
		value="${line#*=}"

		# Trim surrounding whitespace from key
		key="${key#"${key%%[![:space:]]*}"}"
		key="${key%"${key##*[![:space:]]}"}"

		# Strip optional surrounding quotes from value
		if [[ "$value" =~ ^\".*\"$ ]] || [[ "$value" =~ ^\'.*\'$ ]]; then
			value="${value:1:${#value}-2}"
		fi

		CredentialFileKeys+=("$key")
		CredentialFileValues+=("$value")
	done < "$credFile"
}

# Prints the value the credentials file holds for a key, or nothing.
credential_file_value() {
	local i
	for i in "${!CredentialFileKeys[@]}"; do
		if [ "${CredentialFileKeys[$i]}" = "$1" ]; then
			printf '%s' "${CredentialFileValues[$i]}"
			return
		fi
	done
}

# Settles one credential into the shell variable of the same name: the package platform's key
# (<key>_<PLATFORM>) wins over the plain one, and within each the environment wins over the file.
resolve_credential() {
	local key="$1" value=""
	if [ -n "$PackagePlatform" ]; then
		local platformKey="${key}_$(printf '%s' "$PackagePlatform" | tr '[:lower:]' '[:upper:]')"
		value="${!platformKey:-}"
		[ -z "$value" ] && value=$(credential_file_value "$platformKey")
	fi
	[ -z "$value" ] && value="${!key:-}"
	[ -z "$value" ] && value=$(credential_file_value "$key")
	printf -v "$key" '%s' "$value"
}

# Selects which credentials file to read (CLI flag, then default locations),
# loads it and settles every credential for the package's platform. Missing
# files at the default locations are not an error - the user may rely on env vars.
load_credentials() {
	if [ -n "$CredentialsFile" ]; then
		if [ ! -f "$CredentialsFile" ]; then
			echo "[Error] Credentials file not found: $CredentialsFile"
			revert_version
			rm -rf "$TempDir"
			exit 1
		fi
		load_credentials_file "$CredentialsFile"
	else
		# Default locations (canonical first, legacy fallback second)
		local defaultDir="$ScriptDir/../../.."
		if [ -f "$defaultDir/b3d_credentials" ]; then
			load_credentials_file "$defaultDir/b3d_credentials"
		elif [ -f "$defaultDir/ftp_credentials" ]; then
			load_credentials_file "$defaultDir/ftp_credentials"
		fi
	fi

	local key
	for key in "${CredentialKeys[@]}"; do
		resolve_credential "$key"
	done

	# --backend wins; otherwise the credentials file (or environment) chooses; otherwise rclone.
	if [ -z "$Backend" ]; then
		Backend="${B3D_UPLOAD_BACKEND:-rclone}"
	fi
	case "$Backend" in
		rclone|ftp) ;;
		*)
			echo "[Error] Unknown upload backend '$Backend' (use rclone or ftp)"
			revert_version
			rm -rf "$TempDir"
			exit 1
			;;
	esac
}

# -----------------------------------------------
# Version Revert (used on upload failure)
# -----------------------------------------------
revert_version() {
	if [ "$NoBump" = true ]; then
		return
	fi
	if [ "$DryRun" = true ]; then
		return
	fi
	if [ -n "$VersionFile" ] && [ -n "$CurrentVersion" ]; then
		echo "$CurrentVersion" > "$VersionFile"
	fi
}

# -----------------------------------------------
# FTP Upload Backend
# -----------------------------------------------
upload_ftp() {
	if [ -z "$B3D_FTP_URL" ] || [ -z "$B3D_FTP_USER" ] || [ -z "$B3D_FTP_PASS" ]; then
		echo "[Error] Missing FTP credentials. Provide via:"
		echo "  --credentials <file>"
		echo "  Environment variables: B3D_FTP_URL, B3D_FTP_USER, B3D_FTP_PASS"
		echo "  Or a b3d_credentials / ftp_credentials file in the repo parent folder"
		return 1
	fi

	echo ""
	echo "Uploading to: $B3D_FTP_URL/$ArchiveName"

	if [ "$DryRun" = true ]; then
		return 0
	fi

	curl --upload-file "$ArchivePath" \
		--user "$B3D_FTP_USER:$B3D_FTP_PASS" \
		--progress-bar \
		"$B3D_FTP_URL/$ArchiveName"
}

# -----------------------------------------------
# rclone / Cloudflare R2 Upload Backend
# -----------------------------------------------
upload_rclone() {
	require_rclone || return 1

	local target="b3d_r2:$(rclone_remote_base)/$ArchiveName"

	echo ""
	echo "Uploading to: $target (R2 endpoint https://${B3D_R2_ACCOUNT_ID}.r2.cloudflarestorage.com)"

	if [ "$DryRun" = true ]; then
		return 0
	fi

	# Write a temp rclone config (inside TempDir, cleaned up with the rest).
	write_rclone_config

	rclone --config "$TempDir/rclone.conf" copyto "$ArchivePath" "$target" \
		--progress --s3-no-check-bucket
	local status=$?

	if [ $status -eq 0 ] && [ -n "$B3D_R2_PUBLIC_URL" ]; then
		local publicBase="${B3D_R2_PUBLIC_URL%/}"
		local publicPath=""
		if [ -n "$B3D_R2_PATH" ]; then
			local trimmedPath="${B3D_R2_PATH#/}"
			trimmedPath="${trimmedPath%/}"
			[ -n "$trimmedPath" ] && publicPath="$trimmedPath/"
		fi
		echo ""
		echo "Public URL: $publicBase/$publicPath$ArchiveName"
	fi

	return $status
}

# -----------------------------------------------
# Remote Existence Checks
#
# Return 0 when the archive is on the server, 3 when it is confirmed absent and 1 when the
# question could not be answered (missing credentials, network or authorization failure).
# Only a confirmed absence may lead to an upload.
# -----------------------------------------------
exists_ftp() {
	if [ -z "$B3D_FTP_URL" ] || [ -z "$B3D_FTP_USER" ] || [ -z "$B3D_FTP_PASS" ]; then
		echo "[Error] Missing FTP credentials"
		return 1
	fi

	# A HEAD request maps to the FTP SIZE command; curl exits 19 when the file is missing.
	curl --silent --show-error --head --user "$B3D_FTP_USER:$B3D_FTP_PASS" "$B3D_FTP_URL/$ArchiveName" >/dev/null 2>&1
	local status=$?
	case $status in
		0)  return 0 ;;
		19) return 3 ;;
		*)  echo "[Error] FTP existence check failed (curl exit $status)"; return 1 ;;
	esac
}

# Writes the temporary rclone configuration for the R2 remote into $TempDir. Subshell scope
# prevents the restrictive umask from leaking.
write_rclone_config() {
	local rcloneConfig="$TempDir/rclone.conf"
	(
		umask 077
		cat > "$rcloneConfig" <<EOF
[b3d_r2]
type = s3
provider = Cloudflare
access_key_id = $B3D_R2_ACCESS_KEY_ID
secret_access_key = $B3D_R2_SECRET_ACCESS_KEY
endpoint = https://${B3D_R2_ACCOUNT_ID}.r2.cloudflarestorage.com
acl = private
EOF
	)
}

# Prints the bucket path (bucket plus optional prefix) archives live under.
rclone_remote_base() {
	local remoteBase="$B3D_R2_BUCKET"
	if [ -n "$B3D_R2_PATH" ]; then
		local trimmedPath="${B3D_R2_PATH#/}"
		trimmedPath="${trimmedPath%/}"
		[ -n "$trimmedPath" ] && remoteBase="$B3D_R2_BUCKET/$trimmedPath"
	fi
	echo "$remoteBase"
}

# Verifies rclone is installed and the R2 credentials are complete.
require_rclone() {
	if ! command -v rclone >/dev/null 2>&1; then
		echo "[Error] 'rclone' not found on PATH. Install it with:"
		case "$Platform" in
			win32|msys)  echo "          winget install Rclone.Rclone" ;;
			linux-gnu*)  echo "          sudo -v ; curl https://rclone.org/install.sh | sudo bash" ;;
			darwin*)     echo "          brew install rclone" ;;
			*)           echo "          See https://rclone.org/downloads/" ;;
		esac
		echo "        Or run with --backend ftp."
		return 1
	fi

	local missing=()
	[ -z "$B3D_R2_ACCOUNT_ID" ]        && missing+=("B3D_R2_ACCOUNT_ID")
	[ -z "$B3D_R2_ACCESS_KEY_ID" ]     && missing+=("B3D_R2_ACCESS_KEY_ID")
	[ -z "$B3D_R2_SECRET_ACCESS_KEY" ] && missing+=("B3D_R2_SECRET_ACCESS_KEY")
	[ -z "$B3D_R2_BUCKET" ]            && missing+=("B3D_R2_BUCKET")

	if [ ${#missing[@]} -gt 0 ]; then
		echo "[Error] Missing R2 credentials: ${missing[*]}"
		echo "        Provide via --credentials <file> or environment variables."
		return 1
	fi
	return 0
}

exists_rclone() {
	require_rclone || return 1
	write_rclone_config

	# lsf on the exact object prints its name when present and nothing when absent; any other
	# failure (auth, network) is a non-zero exit.
	local listing
	listing=$(rclone --config "$TempDir/rclone.conf" lsf "b3d_r2:$(rclone_remote_base)/$ArchiveName" --s3-no-check-bucket 2>&1)
	local status=$?
	if [ $status -ne 0 ]; then
		echo "[Error] R2 existence check failed: $listing"
		return 1
	fi
	[ -n "$listing" ] && return 0
	return 3
}

# Runs the backend's existence check for $ArchiveName and prints the verdict.
check_exists() {
	local status
	case "$Backend" in
		ftp)    exists_ftp ;;
		rclone) exists_rclone ;;
	esac
	status=$?
	case $status in
		0) echo "present: $ArchiveName" ;;
		3) echo "absent: $ArchiveName" ;;
	esac
	return $status
}

# Uploads $ArchivePath unless --if-missing found it on the server already. Returns 0 when the
# archive is on the server afterwards (uploaded or pre-existing), non-zero otherwise.
upload_archive() {
	if [ "$IfMissing" = true ]; then
		check_exists
		local status=$?
		if [ $status -eq 0 ]; then
			echo "Archive already on server, not uploading."
			return 0
		elif [ $status -ne 3 ]; then
			return 1
		fi
	fi

	case "$Backend" in
		ftp)    upload_ftp ;;
		rclone) upload_rclone ;;
	esac
}

# -----------------------------------------------
# Parse Arguments
# -----------------------------------------------
while [[ $# -gt 0 ]]; do
	case "$1" in
		--backend)
			Backend="$2"
			shift 2
			;;
		--no-upload)
			NoUpload=true
			shift
			;;
		--no-bump)
			NoBump=true
			shift
			;;
		--dry-run)
			DryRun=true
			shift
			;;
		--credentials)
			CredentialsFile="$2"
			# Made absolute now because the script changes directory into the package folder before reading it
			if [ -f "$CredentialsFile" ]; then
				CredentialsFile="$(cd "$(dirname "$CredentialsFile")" && pwd)/$(basename "$CredentialsFile")"
			fi
			shift 2
			;;
		--platform)
			PlatformOverride="$2"
			shift 2
			;;
		--folder)
			FolderOverride="$2"
			shift 2
			;;
		--output)
			OutputFolder="$2"
			NoUpload=true
			shift 2
			;;
		--archive)
			PreparedArchive="$2"
			shift 2
			;;
		--version)
			VersionOverride="$2"
			NoBump=true
			shift 2
			;;
		--exists)
			CheckExists=true
			shift
			;;
		--if-missing)
			IfMissing=true
			shift
			;;
		--list)
			ListPackages=true
			shift
			;;
		--check-outdated)
			CheckOutdated=true
			shift
			;;
		--help|-h)
			show_usage
			exit 0
			;;
		-*)
			echo "[Error] Unknown option: $1"
			show_usage
			exit 1
			;;
		*)
			if [ -z "$PackageName" ]; then
				PackageName="$1"
			else
				echo "[Error] Multiple package names provided"
				show_usage
				exit 1
			fi
			shift
			;;
	esac
done

# Validate an explicit backend selection; the default is resolved once credentials are loaded.
case "$Backend" in
	""|ftp|rclone) ;;
	*)
		echo "[Error] Unknown backend: $Backend (expected 'ftp' or 'rclone')"
		exit 1
		;;
esac

# If --list flag, show available packages
if [ "$ListPackages" = true ]; then
	list_packages
	exit 0
fi

# If --check-outdated flag, check for outdated packages
if [ "$CheckOutdated" = true ]; then
	check_outdated
	exit 0
fi

# -----------------------------------------------
# Platform Detection
#
# The archive suffix names the platform the package belongs to, which is the host unless a
# platform was given (console builds cross-compile from a Windows host, and a platform overlay
# may ship host tooling as its own package).
# -----------------------------------------------
if [ -n "$PlatformOverride" ]; then
	PlatformSuffix="$PlatformOverride"
elif [[ "$Platform" == "win32" || "$Platform" == "msys" ]]; then
	PlatformSuffix="Win32"
elif [[ "$Platform" == "darwin"* ]]; then
	PlatformSuffix="MacOS"
elif [[ "$Platform" == "linux-gnu"* ]]; then
	PlatformSuffix="Linux"
else
	echo "[Error] Unknown platform: $Platform"
	exit 1
fi

# -----------------------------------------------
# Prepared Archive
#
# An archive produced earlier (e.g. by a CI build) carries its own name, so it is checked or
# uploaded as-is without touching any package folder or version stamp. The name also carries the
# platform the package belongs to (<Package>_<Platform>_<Version>.tar.gz, or
# <Package>_<Version>.tar.gz for a platform-independent one), which picks the upload location.
# -----------------------------------------------
if [ -n "$PreparedArchive" ]; then
	if [ -n "$PackageName" ]; then
		echo "[Error] --archive cannot be combined with a package name"
		exit 1
	fi
	# An existence check only needs the archive's name, so the file itself may be absent locally.
	if [ "$CheckExists" != true ] && [ ! -f "$PreparedArchive" ]; then
		echo "[Error] Archive not found: $PreparedArchive"
		exit 1
	fi

	ArchivePath="$PreparedArchive"
	ArchiveName=$(basename "$PreparedArchive")

	# Package names carry no underscore, so the platform is the middle segment when there is one.
	if [[ "$ArchiveName" =~ ^[^_]+(_([^_]+))?_[0-9]+\.tar\.gz$ ]]; then
		PackagePlatform="${BASH_REMATCH[2]}"
	else
		echo "[Error] Archive name '$ArchiveName' is not of the form <Package>[_<Platform>]_<Version>.tar.gz"
		exit 1
	fi
	if [ -n "$PlatformOverride" ] && [ "$PlatformOverride" != "$PackagePlatform" ]; then
		echo "[Error] --platform $PlatformOverride does not match the archive's platform (${PackagePlatform:-none})"
		exit 1
	fi

	TempDir=$(mktemp -d)
	echo "Prepared archive: $ArchiveName (platform: ${PackagePlatform:-independent})"

	load_credentials
	if [ "$CheckExists" = true ]; then
		check_exists
		status=$?
		rm -rf "$TempDir"
		exit $status
	fi

	echo "Backend: $Backend"
	upload_archive
	UploadStatus=$?
	rm -rf "$TempDir"
	if [ $UploadStatus -ne 0 ]; then
		echo "[Error] Failed to upload archive"
		exit 1
	fi
	echo "Upload complete: $ArchiveName"
	exit 0
fi

# If no package name, show help
if [ -z "$PackageName" ]; then
	show_usage
	exit 0
fi

echo "Platform: $PlatformSuffix"

# -----------------------------------------------
# Package Resolution
# -----------------------------------------------
IsPlatformSpecific=true

case "$PackageName" in
	FrameworkData)
		PackageFolder="$FrameworkDir/Data"
		ArchivePrefix="FrameworkData"
		IsPlatformSpecific=false
		;;
	FrameworkDataRaw)
		PackageFolder="$FrameworkDir/Data/Raw"
		ArchivePrefix="FrameworkDataRaw"
		IsPlatformSpecific=false
		;;
	FrameworkDocumentation)
		PackageFolder="$FrameworkDir/Documentation"
		ArchivePrefix="FrameworkDocumentation"
		IsPlatformSpecific=false
		;;
	ExampleData)
		PackageFolder="$FrameworkDir/Examples/Data"
		ArchivePrefix="ExampleData"
		IsPlatformSpecific=false
		;;
	EditorData)
		PackageFolder="$RootDir/Data"
		ArchivePrefix="EditorData"
		IsPlatformSpecific=false
		;;
	EditorDataRaw)
		PackageFolder="$RootDir/Data/Raw"
		ArchivePrefix="EditorDataRaw"
		IsPlatformSpecific=false
		;;
	*)
		# A dependency lives in the shared Dependencies folder, unless its platform is an overlay with a
		# Dependencies folder of its own (the same rule as B3DGetBundledDependencyFolder in CMake).
		if [ -n "$FolderOverride" ]; then
			PackageFolder="$FolderOverride"
		elif [ -d "$FrameworkDir/Platform/$PlatformSuffix/Dependencies" ]; then
			PackageFolder="$FrameworkDir/Platform/$PlatformSuffix/Dependencies/$PackageName"
		else
			PackageFolder="$FrameworkDir/Dependencies/$PackageName"
		fi
		ArchivePrefix="$PackageName"
		if [ ! -d "$PackageFolder" ]; then
			echo "[Error] Package not found: $PackageName"
			echo ""
			echo "Run with --list to see available packages."
			exit 1
		fi
		;;
esac

if [ "$IsPlatformSpecific" = true ]; then
	PackagePlatform="$PlatformSuffix"
fi

echo "Package folder: $PackageFolder"

VersionFile="$PackageFolder/.version"
ReqVersionFile="$PackageFolder/.reqversion"
ManifestFile="$PackageFolder/DataPackageManifest.txt"

# -----------------------------------------------
# Version Management
# -----------------------------------------------
if [ -n "$VersionOverride" ]; then
	CurrentVersion="$VersionOverride"
elif [ -f "$ReqVersionFile" ]; then
	CurrentVersion=$(tr -d '\r\n' < "$ReqVersionFile")
else
	CurrentVersion=0
fi

if [ "$NoBump" = true ]; then
	if [ "$CurrentVersion" -le 0 ]; then
		echo "[Error] --no-bump requires an existing .reqversion (current is 0 or missing)"
		exit 1
	fi
	NewVersion=$CurrentVersion
	echo "Current version: $CurrentVersion (re-uploading without bump)"
else
	NewVersion=$((CurrentVersion + 1))
	echo "Current version: $CurrentVersion"
	echo "New version: $NewVersion"
fi

# Update .version file (will be included in archive)
if [ "$DryRun" = false ]; then
	echo "$NewVersion" > "$VersionFile"
fi

# -----------------------------------------------
# File List Generation
# -----------------------------------------------
TempDir=$(mktemp -d)
FileListPath="$TempDir/filelist.txt"

PackageBaseName=$(basename "$PackageFolder")

if [ -f "$ManifestFile" ]; then
	echo "Using manifest file: $ManifestFile"
	# Read manifest (strip Windows line endings) and add to file list
	while IFS= read -r line || [ -n "$line" ]; do
		# Skip empty lines and comments
		if [ -n "$line" ] && [[ "$line" != \#* ]]; then
			echo "$line" >> "$FileListPath"
		fi
	done < <(tr -d '\r' < "$ManifestFile")
else
	echo "No manifest file found, packaging all files..."
	# Generate file list excluding dotfiles (except .version)
	cd "$PackageFolder"
	find . -type f ! -name ".*" ! -name "DataPackageManifest.txt" | sed 's|^\./||' >> "$FileListPath"
	find . -type f -name ".version" | sed 's|^\./||' >> "$FileListPath"
fi

if [ "$DryRun" = true ]; then
	echo ""
	echo "Files to be packaged:"
	cat "$FileListPath"
	echo ""
fi

# -----------------------------------------------
# Archive Creation
# -----------------------------------------------
if [ "$IsPlatformSpecific" = true ]; then
	ArchiveName="${ArchivePrefix}_${PlatformSuffix}_${NewVersion}.tar.gz"
else
	ArchiveName="${ArchivePrefix}_${NewVersion}.tar.gz"
fi

ArchivePath="$TempDir/$ArchiveName"

# An existence query needs only the archive name, so answer it before packaging anything.
if [ "$CheckExists" = true ]; then
	load_credentials
	check_exists
	status=$?
	rm -rf "$TempDir"
	exit $status
fi

echo "Creating archive: $ArchiveName"

if [ "$DryRun" = false ]; then
	cd "$PackageFolder"

	# GNU tar and BSD tar (macOS default) spell path rewriting differently
	if tar --version 2>&1 | grep -qi "bsdtar"; then
		tar -czf "$ArchivePath" -s ",^,${ArchivePrefix}/," -T "$FileListPath"
	else
		tar -czf "$ArchivePath" --transform "s,^,${ArchivePrefix}/," -T "$FileListPath"
	fi

	if [ $? -ne 0 ]; then
		echo "[Error] Failed to create archive"
		revert_version
		rm -rf "$TempDir"
		exit 1
	fi

	FullArchivePath=$(realpath "$ArchivePath")
	echo ""
	echo "Archive created successfully!"
	echo "  Path: $FullArchivePath"
	echo "  Size: $(du -h "$ArchivePath" | cut -f1)"
fi

# -----------------------------------------------
# Upload
# -----------------------------------------------
if [ "$NoUpload" = true ]; then
	echo ""
	echo "Skipping upload (--no-upload specified)"
	if [ -n "$OutputFolder" ] && [ "$DryRun" = false ]; then
		mkdir -p "$OutputFolder"
		cp "$ArchivePath" "$OutputFolder/$ArchiveName"
		FullArchivePath=$(realpath "$OutputFolder/$ArchiveName")
		rm -rf "$TempDir"
	fi
	echo "Archive location: $FullArchivePath"

	# Still update reqversion since archive was created successfully
	if [ "$DryRun" = false ] && [ "$NoBump" = false ]; then
		echo "$NewVersion" > "$ReqVersionFile"
	fi

	echo ""
	echo "Upload complete!"
	exit 0
fi

# Load credentials (file + env). On failure, revert version and exit.
load_credentials

echo ""
echo "Backend: $Backend"

upload_archive
UploadStatus=$?

if [ $UploadStatus -ne 0 ]; then
	echo "[Error] Failed to upload archive"
	revert_version
	rm -rf "$TempDir"
	exit 1
fi

# -----------------------------------------------
# Version Finalization
# -----------------------------------------------
if [ "$DryRun" = false ] && [ "$NoBump" = false ]; then
	echo "$NewVersion" > "$ReqVersionFile"
fi

# The server now holds these contents, so the folder no longer counts as an unpublished source build.
if [ "$DryRun" = false ]; then
	rm -f "$PackageFolder/.builtfromsource"
fi

# Cleanup
rm -rf "$TempDir"

echo ""
echo "======================================================================"
echo "Upload complete!"
echo "======================================================================"
echo ""
echo "Package: $PackageName"
echo "Archive: $ArchiveName"
echo "Version: $NewVersion"
