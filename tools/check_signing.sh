#!/bin/bash
# SPDX-License-Identifier: MIT
# Says why Azure Artifact Signing refuses, without printing any of the values.
# Needs AZURE_CLIENT_ID, AZURE_TENANT_ID, ENDPOINT, ACCOUNT, PROFILE_NAME and a signed-in Azure CLI.
shape() { if [[ "$2" =~ $3 ]]; then echo "$1: looks right"; else echo "$1: WRONG FORMAT, expected $4 (it has ${#2} characters)"; fi; }
guid='^[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$'
shape AZURE_CLIENT_ID "$AZURE_CLIENT_ID" "$guid" 'an ID like 1a2b3c4d-...'
shape AZURE_TENANT_ID "$AZURE_TENANT_ID" "$guid" 'an ID like 1a2b3c4d-...'
[ "$AZURE_CLIENT_ID" != "$AZURE_TENANT_ID" ] || echo "AZURE_CLIENT_ID and AZURE_TENANT_ID are the SAME"
shape ARTIFACT_SIGNING_ENDPOINT "$ENDPOINT" '^https://[a-z0-9]+\.codesigning\.azure\.net/?$' 'https://REGION.codesigning.azure.net/'
shape ARTIFACT_SIGNING_ACCOUNT "$ACCOUNT" '^[A-Za-z][A-Za-z0-9-]{1,22}[A-Za-z0-9]$' '3 to 24 letters, digits and hyphens'
shape ARTIFACT_SIGNING_PROFILE "$PROFILE_NAME" '^[A-Za-z][A-Za-z0-9-]{3,98}[A-Za-z0-9]$' '5 to 100 letters, digits and hyphens'
[ "$ACCOUNT" != "$PROFILE_NAME" ] || echo "ARTIFACT_SIGNING_ACCOUNT and ARTIFACT_SIGNING_PROFILE are the SAME"

token=$(az account get-access-token --scope https://codesigning.azure.net/.default --query accessToken -o tsv | tr -d '\r') || exit 0
[ -n "$token" ] || { echo 'No token for the signing service'; exit 0; }
echo "::add-mask::$token"
ask() { curl -s -o /dev/null -m 20 -w '%{http_code}' -H "Authorization: Bearer $token" "$1/codesigningaccounts/$2/certificateprofiles/$3/sign/rootcert?api-version=2022-06-15-preview"; }
here=${ENDPOINT%/}
echo "The service's answers (200 = allowed, 403 = refused, 404 = not found):"
echo "  your endpoint, account and profile: $(ask "$here" "$ACCOUNT" "$PROFILE_NAME")"
echo "  your account, a made-up profile:    $(ask "$here" "$ACCOUNT" no-such-profile-here)"
echo "  a made-up account:                  $(ask "$here" nosuchaccounthere "$PROFILE_NAME")"
for r in eus cus scus wcus wus wus2 wus3 neu weu plc swn brs jpe krc; do
  c=$(ask "https://$r.codesigning.azure.net" "$ACCOUNT" "$PROFILE_NAME")
  same=; [ "$here" != "https://$r.codesigning.azure.net" ] || same='  <- the endpoint you entered'
  echo "  region $r: $c$same"
done
exit 0
