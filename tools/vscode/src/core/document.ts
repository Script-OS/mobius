import { isMobiusFilePath } from './compiler';

export interface MobiusDocumentLike {
    languageId: string;
    uri: {
        scheme: string;
        fsPath: string;
    };
}

export function isMobiusDocument(document: MobiusDocumentLike): boolean {
    return document.uri.scheme === 'file' &&
        document.languageId === 'mobius' &&
        isMobiusFilePath(document.uri.fsPath);
}
