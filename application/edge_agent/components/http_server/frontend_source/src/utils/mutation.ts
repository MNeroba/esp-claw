import { MutationOutcomeError } from '../api/mutation';
import { t } from '../i18n';

/**
 * Localized message for a mutation that was reconciled after an uncertain
 * HTTP outcome. Confirmed server errors keep their original message so
 * existing page-specific handling is unchanged.
 */
export function mutationErrorText(error: unknown, fallback: string): string {
  if (error instanceof MutationOutcomeError) {
    return error.outcome === 'unknown'
      ? (t('mutationOutcomeUnknown') as string)
      : (t('mutationOutcomeNotApplied') as string);
  }
  if (error instanceof Error) return error.message || fallback;
  return fallback;
}
