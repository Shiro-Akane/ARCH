import { useState } from 'react';
import type { ReactNode } from 'react';
import type { InitReference } from '../data/plotVolume';
import { Reference } from './useVolumeReference';

/** One immutable accepted sample, retained only while this Studio app is open. */
export function VolumeReferenceProvider({ children }: { children: ReactNode }) {
    const [pin, save] = useState<InitReference>();
    return <Reference.Provider value={{pin, save}}>{children}</Reference.Provider>;
}
